#include "html_page_table.h"
#include "html_page_boxes.h"
#include "html_page_scroll.h"
#include "html_scene_limits.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>
#include <span>
#include <stdexcept>
#include <utility>

namespace bookcore::html::typeset {
namespace {

float inset_x(const TableCell& c) {
    return c.padding.horizontal() + c.left.size + c.right.size;
}

float above(const TableCell& c) { return c.padding.top + c.top.size; }
float below(const TableCell& c) { return c.padding.bottom + c.bottom.size; }

// What a table of this height has for its rows.
float rows_room(const Table& t, float height) { return height - 2 * t.spacing_y - t.frame_top() - t.frame_bottom(); }

// Columns are laid out from the left and mirrored for a right-to-left table.
double first_column(const Table& t, float x) { return x + (t.rtl ? t.frame_right() : t.frame_left()) + t.spacing_x; }
float last_column(const Table& t, float x, float width) { return x + width - (t.rtl ? t.frame_left() : t.frame_right()); }

struct Track {
    double floor = 0, minimum = 0, preferred = 0, requested = -1, share = -1;
};

// Content widths are constrained by unbreakable runs. In a narrow viewport
// reduce those runs down towards the cell insets and wrap at graphemes.
std::vector<Track> measure_tracks(const Table& t, const TableTypesetter& type, float room);
std::vector<float> distribute(const Table& t, std::vector<Track> tracks, double space, float x, float width);

// Border-box sizes of one flex line (CSS flexbox 9.7): each item starts at
// its basis, the difference is shared by the grow or shrink factors, and an
// item that reaches its limit leaves the rest to the others.
struct FlexItem { double base, least, most; };

std::vector<FlexItem> flex_items(const Table& t, const std::vector<Track>& tracks) {
    std::vector<FlexItem> items;
    std::vector<double> insets(t.columns, 0);
    for (const auto& c : t.rows.front().cells) insets.at(c.column) = inset_x(c);
    for (std::size_t i = 0; i < t.columns; ++i) {
        const auto& f = t.flex[i];
        if (f.space) { items.push_back({f.basis, 0, std::numeric_limits<double>::infinity()}); continue; }
        const double most = f.most >= 0 ? f.most + insets[i] : std::numeric_limits<double>::infinity();
        double least = f.least >= 0 ? f.least + insets[i] : std::max(tracks[i].floor, tracks[i].minimum);
        if (f.least < 0 && f.content >= 0) least = std::min(least, double(f.content) + insets[i]);
        least = std::max(std::min(least, most), insets[i]);
        items.push_back({f.basis >= 0 ? f.basis + insets[i] : tracks[i].preferred, least, std::max(least, most)});
    }
    return items;
}

std::vector<float> flex_edges(const Table& t, const std::vector<Track>& tracks, float x, float width) {
    const auto items = flex_items(t, tracks);
    std::vector<double> sizes(items.size());
    std::vector<bool> frozen(items.size(), false);
    double used = 0;
    for (const auto& item : items) used += std::clamp(item.base, item.least, item.most);
    const bool growing = used < width;
    for (std::size_t left = items.size(); left;) {
        double space = width, factors = 0;
        for (std::size_t i = 0; i < items.size(); ++i) {
            space -= frozen[i] ? sizes[i] : items[i].base;
            if (!frozen[i]) factors += growing ? t.flex[i].grow : t.flex[i].shrink * items[i].base;
        }
        double over = 0;
        std::vector<int> limit(items.size(), 0);
        for (std::size_t i = 0; i < items.size(); ++i) {
            if (frozen[i]) continue;
            const double factor = growing ? t.flex[i].grow : t.flex[i].shrink * items[i].base;
            double size = items[i].base;
            if (factors > 0 && (space > 0) == growing)
                size += space * factor / (growing ? std::max(1., factors) : factors);
            sizes[i] = std::clamp(size, items[i].least, items[i].most);
            limit[i] = sizes[i] > size ? 1 : sizes[i] < size ? -1 : 0;
            over += sizes[i] - size;
        }
        for (std::size_t i = 0; i < items.size(); ++i) {
            if (frozen[i] || (over > 1e-6 && limit[i] <= 0) || (over < -1e-6 && limit[i] >= 0)) continue;
            frozen[i] = true;
            --left;
        }
    }
    // A line that still does not fit gives way like a table's columns.
    const double total = std::accumulate(sizes.begin(), sizes.end(), 0.);
    if (!std::isfinite(total)) throw Unplaceable("Flex sizes are not finite");
    if (total > width) for (auto& size : sizes) size *= width / total;
    std::vector<float> edges{x};
    double at = x;
    for (const auto size : sizes) edges.push_back(static_cast<float>(at += size));
    return edges;
}

// table-layout:fixed (CSS 2.1 17.5.2.1): <col> widths, then the first row's,
// then equal shares of the rest. Lengths may widen the table.
std::vector<float> fixed_edges(const Table& t, const std::vector<Track>& tracks, double spacing, double least,
                               float& x, float& width) {
    double lengths = 0, shares = 0;
    std::size_t automatic = 0;
    for (const auto& tr : tracks) {
        if (tr.share >= 0) shares += tr.share;
        else if (tr.requested >= 0) lengths += std::max(tr.requested, tr.floor);
        else ++automatic;
    }
    double floors = spacing;
    for (const auto& tr : tracks)
        floors += tr.share < 0 && tr.requested >= 0 ? std::max(tr.requested, tr.floor) : tr.floor;
    const double wanted = std::max({double(width), least, floors});
    double scale = 1;
    if (t.room > 0) {
        x = std::max(t.x - (float(wanted) - width) * t.align, t.x - (t.room - t.width) * t.align);
        width = static_cast<float>(wanted);
    } else if (floors > width) {
        scale = std::max(0., width - spacing) / std::max(1e-6, floors - spacing);
    }
    const double inner = usable_width(float(width - spacing));
    double rest = std::max(0., inner - lengths * scale);
    // Percentages give way to lengths and to columns without a width.
    const double asked = shares * inner, reserve = automatic ? rest * automatic / t.columns : 0;
    const double given = std::min(asked, std::max(0., rest - (asked > rest - reserve ? reserve : 0)));
    std::vector<double> sizes;
    double used = 0;
    for (const auto& tr : tracks) {
        const double size = tr.share >= 0 ? (shares > 0 ? given * tr.share / shares : 0) :
                            tr.requested >= 0 ? std::max(tr.requested, tr.floor) * scale :
                            std::max(0., rest - given) / automatic;
        sizes.push_back(std::max(size, tr.floor * scale));
        used += sizes.back();
    }
    // What no column asked for goes to the specified ones in proportion,
    // to lengths before percentages.
    if (used < inner - 1e-6) {
        const double extra = inner - used, base = lengths > 0 ? lengths * scale : used;
        for (std::size_t i = 0; i < sizes.size(); ++i)
            if (!(lengths > 0) || tracks[i].share < 0)
                sizes[i] += extra * (base > 0 ? std::min(1., sizes[i] / base) : 1. / t.columns);
    } else if (used > inner + 1e-6) {
        for (auto& size : sizes) size *= inner / used;
    }
    double at = first_column(t, x);
    std::vector<float> edges{static_cast<float>(at)};
    for (const auto size : sizes) edges.push_back(static_cast<float>(at += size + t.spacing_x));
    edges.back() = last_column(t, x, width);
    return edges;
}

// An automatic width shrinks to the max-content width when that is
// narrower (CSS 2 automatic table layout), like nested tables
// (M3 A). `x` and `width` return the resolved box.
std::vector<float> share_edges(const Table& t, std::vector<float> edges) {
    for (std::size_t i = 1; i < t.shared.size() && i + 1 < edges.size(); ++i)
        edges[i] = std::max(edges[i - 1], std::min(edges[i] + t.shared[i], edges.back()));
    return edges;
}

std::vector<float> columns(const Table& t, const TableTypesetter& type, float room, float& x, float& width) {
    if (!t.columns) throw Unplaceable("No space for table columns");
    auto tracks = measure_tracks(t, type, room);
    // Columns are sized with half of each border between them, as the width
    // of a <col> is already.
    const auto share = [&](std::size_t i, double amount) {
        auto& track = tracks[i];
        const bool given = i < t.widths.size() && t.widths[i] >= 0 && track.requested <= t.widths[i];
        for (auto field : {&Track::floor, &Track::minimum, &Track::preferred, &Track::requested})
            if (track.*field >= 0 && !(given && field == &Track::requested))
                track.*field = std::max(0., track.*field + amount);
    };
    for (std::size_t i = 1; i < t.shared.size(); ++i)
        if (t.shared[i] != 0) share(i - 1, -t.shared[i]), share(i, t.shared[i]);
    x = t.x;
    width = t.width;
    if (!t.flex.empty()) return flex_edges(t, tracks, x, width);
    const double spacing = t.around();
    // A caption is never narrower than its longest word, nor is its table.
    double least = 0;
    if (t.caption) {
        const auto& c = *t.caption;
        least = c.content.start + c.content.end + type.intrinsic(c, std::numeric_limits<float>::infinity()).minimum;
        least = std::min(least, double(std::max(t.room, width)));
    }
    if (t.fixed) return share_edges(t, fixed_edges(t, tracks, spacing, least, x, width));
    if (!t.fixed && t.requested_width < 0 && t.requested_fraction < 0) {
        double preferred = spacing;
        for (const auto& tr : tracks) preferred += std::max({tr.floor, tr.minimum, tr.preferred, tr.requested});
        preferred = std::max(preferred, least);
        if (preferred > 0 && preferred < width) {
            const auto narrow = static_cast<float>(preferred);
            x += (width - narrow) * t.align;
            width = narrow;
        }
    }
    if (t.room > 0) {
        // Words are not broken to fit a page: a wider table is panned.
        double minimum = spacing;
        for (const auto& tr : tracks) minimum += std::max(tr.floor, tr.minimum);
        const auto wanted = std::max({least, minimum, double(t.requested_width)});
        if (wanted > width + .5) {
            x = std::max(t.x - std::max(0.f, float(wanted) - width) * t.align, t.x - (t.room - t.width) * t.align);
            width = static_cast<float>(wanted);
        }
    }
    const auto space = usable_width(float(width - spacing));
    return share_edges(t, distribute(t, std::move(tracks), space, x, width));
}

std::vector<Track> measure_tracks(const Table& t, const TableTypesetter& type, float room) {
    std::vector<Track> tracks(t.columns);
    for (std::size_t i = 0; i < t.widths.size(); ++i) tracks.at(i).requested = t.widths[i];
    for (std::size_t i = 0; i < t.shares.size(); ++i) tracks.at(i).share = t.shares[i];
    const auto set = [&](std::size_t i) { return tracks.at(i).requested >= 0; };
    std::vector<bool> from_column(t.columns);
    for (std::size_t i = 0; i < t.columns; ++i) from_column[i] = set(i);

    struct Span { const TableCell* cell; CellWidths widths; bool requested; };
    std::vector<Span> spans;
    for (const auto& row : t.rows) {
        type.check();
        const bool first = &row == &t.rows.front();
        for (const auto& c : row.cells) {
            const auto w = t.fixed ? CellWidths{} : type.intrinsic(c.content, room - above(c) - below(c));
            const bool request = c.width >= 0 && (!t.fixed || first);
            if (t.fixed && c.colspan > 1) {
                // A spanning first cell shares its width among its columns.
                if (request) for (auto i = c.column; i < c.column + c.colspan; ++i) {
                    if (from_column[i]) continue;
                    tracks[i].requested = std::max(0., (c.width + inset_x(c) - (c.colspan - 1.) * t.spacing_x) / c.colspan);
                    if (c.share >= 0) tracks[i].share = c.share / c.colspan;
                }
                continue;
            }
            if (c.colspan > 1) {
                spans.push_back({&c, w, request});
                continue;
            }
            auto& tr = tracks.at(c.column);
            const double inset = inset_x(c);
            tr.floor = std::max(tr.floor, inset + w.indivisible);
            tr.minimum = std::max(tr.minimum, inset + w.minimum);
            tr.preferred = std::max(tr.preferred, inset + w.preferred);
            if (request && (!t.fixed || tr.requested < 0)) {
                // A percentage is of the table, padding and borders included.
                tr.requested = std::max(tr.requested, c.share >= 0 ? double(c.share) * t.width : inset + c.width);
                if (t.fixed) tr.share = c.share + (c.framed_share && t.width > 0 ? float(inset / t.width) : 0.f);
                else if (c.share >= 0) tr.share = std::max(tr.share, double(c.share));
            }
        }
    }
    std::stable_sort(spans.begin(), spans.end(), [](const auto& a, const auto& b) {
        return a.cell->colspan < b.cell->colspan;
    });
    for (const auto& span : spans) {
        const auto& c = *span.cell;
        const auto add = [&](double Track::*field, double demand) {
            const double needed = demand + inset_x(c) - (c.colspan - 1) * t.spacing_x;
            double current = 0;
            std::size_t free = 0;
            for (auto i = c.column; i < c.column + c.colspan; ++i) {
                current += std::max(0., tracks.at(i).*field);
                free += tracks[i].requested < 0;
            }
            if (needed <= current) return;
            for (auto i = c.column; i < c.column + c.colspan; ++i) {
                if (free && tracks[i].requested >= 0) continue;
                auto& target = tracks[i].*field;
                target = std::max(0., target) + (needed - current) / (free ? free : c.colspan);
            }
        };
        add(&Track::floor, span.widths.indivisible);
        add(&Track::minimum, span.widths.minimum);
        add(&Track::preferred, span.widths.preferred);
        if (span.requested) add(&Track::requested, c.width);
    }
    return tracks;
}

std::vector<float> distribute(const Table& t, std::vector<Track> tracks, double space, float x0, float width) {
    std::vector<double> sizes;
    for (const auto& tr : tracks) sizes.push_back(tr.floor);
    double left = space - std::accumulate(sizes.begin(), sizes.end(), 0.);
    // Only margins, borders and single graphemes are rigid. When the page
    // cannot hold them, every column gives way alike and its content overlaps.
    if (!std::isfinite(left)) throw Unplaceable("Table widths are not finite");
    if (left < 0) {
        const double total = space - left;
        for (auto& size : sizes) size *= space / total;
        left = 0;
    }
    const auto grow = [&](auto target) {
        double needed = 0;
        for (std::size_t i = 0; i < t.columns; ++i)
            needed += std::max(0., target(tracks[i]) - sizes[i]);
        if (needed <= 0 || left <= 0) return;
        const auto scale = std::min(1., left / needed);
        for (std::size_t i = 0; i < t.columns; ++i)
            sizes[i] += scale * std::max(0., target(tracks[i]) - sizes[i]);
        left = std::max(0., left - needed);
    };
    grow([](const Track& tr) { return tr.minimum; });
    const auto free = std::count_if(tracks.begin(), tracks.end(), [](const auto& tr) { return tr.requested < 0; });
    grow([](const Track& tr) { return tr.requested; });
    grow([](const Track& tr) { return tr.requested < 0 ? tr.preferred : 0.; });
    // Extra room in automatic layout follows the relative max-content
    // contributions of unconstrained columns. Without any, lengths grow in
    // proportion, and percentages only where there are no lengths.
    const bool lengths = std::ranges::any_of(tracks, [](const auto& tr) { return tr.requested >= 0 && tr.share < 0; });
    std::vector<double> weights;
    for (std::size_t i = 0; i < t.columns; ++i)
        weights.push_back(free ? (tracks[i].requested < 0 ? tracks[i].preferred : 0)
                               : lengths && tracks[i].share >= 0 ? 0 : sizes[i]);
    const double weight = std::accumulate(weights.begin(), weights.end(), 0.);
    double x = first_column(t, x0);
    std::vector<float> edges{static_cast<float>(x)};
    for (std::size_t i = 0; i < t.columns; ++i) {
        if (weight > 0) sizes[i] += left * weights[i] / weight;
        else if (!free || tracks[i].requested < 0) sizes[i] += left / (free ? free : t.columns);
        x += sizes[i] + t.spacing_x;
        edges.push_back(static_cast<float>(x));
    }
    edges.back() = last_column(t, x0, width);
    return edges;
}

struct CellBox {
    const TableCell* style;
    float x, width;
    bool start, end;
    float before = 0, after = 0;
    std::vector<LocalLine> lines;
    std::uint32_t row = 0;  // the background of the row it begins in
};

struct Slice {
    std::size_t first = 0, end = 0;
    float above = 0;
};
struct Part {
    float height = 0;
    std::vector<Slice> cells;
};

struct RowBox {
    const TableRow* style = nullptr;
    float height = 0, baseline = -1;
    std::vector<CellBox> cells;
    std::vector<Part> parts;
    bool repeat = false;
    bool joined = false;  // a line of a spanning cell crosses into the next row
    float opening = 0;
};

struct Group {
    std::size_t begin = 0, work = 0;
    std::vector<RowBox> rows;
    std::size_t end() const { return begin + rows.size(); }
};

float line_height(const std::vector<LocalLine>& lines) {
    float h = 0;
    for (const auto& l : lines) h += l.height;
    return h;
}

// The height that is aligned in the row: a flex item keeps its own.
float content_height(const CellBox& cell) {
    const auto lines = line_height(cell.lines);
    return cell.style->fitted ? std::max(cell.style->height, lines) : lines;
}

// The first line of text, or the end of a cell without one.
float first_baseline(const std::vector<LocalLine>& lines) {
    float y = 0;
    for (const auto& l : lines) {
        if (l.baseline >= 0) return y + l.baseline;
        y += l.height;
    }
    return y;
}

void fill(TablePage& out, Box box, std::uint32_t color) {
    if (!(color >> 24) || box.width <= 0 || box.height <= 0) return;
    if (out.commands.size() >= detail::scene_command_limit)
        throw std::length_error("Table paint limit reached");
    Command c{};
    c.kind = CommandKind::Fill;
    c.box = box;
    c.color = color;
    out.commands.push_back(std::move(c));
}

void rule(TablePage& out, Box box, const detail::BorderRule& edge) {
    detail::rule_commands(box, edge, [&](Command c) {
        if (out.commands.size() >= detail::scene_command_limit)
            throw std::length_error("Table paint limit reached");
        out.commands.push_back(std::move(c));
    });
}

void anchor(TablePage& out, const std::string& id, Box box) {
    if (!id.empty()) out.anchors.emplace_back(id, box);
}

// A cell with more to paint than a color and borders, or one across rows, is
// painted whole when its extent on the page is known.
struct Ground {
    const TableCell* cell;
    std::size_t at;  // where its commands belong
    Box area;
    bool opens, closes;
    std::uint32_t row = 0;  // the color of the row below that of the cell
    bool flat = false;      // colors only
};

void paint(TablePage& out, std::vector<Ground>& grounds, const Table& table, float table_x, float table_width,
           const RowBox& row, std::size_t index, float top, float table_top, bool copy, bool next_row,
           const Axes& axes, float slot) {
    const auto& part = row.parts.at(index);
    const auto h = part.height;
    const auto bounds = axes.map(table_x + table.frame_left() + table.spacing_x, table_top + top,
                                 table_width - table.frame_left() - table.frame_right() - 2 * table.spacing_x, h, slot);
    if (!copy && !index) anchor(out, row.style->id, bounds);
    // Between separated cells the table shows, not the row. Neither does it
    // show behind a cell which began in another one.
    const bool banded = table.spacing_x <= 0 &&
                        std::ranges::none_of(row.cells, [](const auto& c) { return c.style->rowspan > 1; });
    if (banded) fill(out, bounds, row.style->background);
    for (std::size_t k = 0; k < row.cells.size(); ++k) {
        const auto& cell = row.cells[k];
        const auto& c = *cell.style;
        const auto& slice = part.cells.at(k);
        bool start = cell.start && !index;
        bool end = cell.end && index + 1 == row.parts.size();
        auto extent = h + (!cell.end && next_row ? table.spacing_y : 0);
        float box_top = top;
        if (c.fitted) {
            // Its box begins and ends where its content does.
            const bool opens = !slice.first && (slice.end || (cell.lines.empty() && !index));
            const bool closes = slice.end == cell.lines.size() && (slice.end > slice.first || (cell.lines.empty() && !index));
            if (!opens && !closes && slice.end == slice.first) continue;
            float inner = 0;
            for (auto i = slice.first; i < slice.end; ++i) inner += cell.lines[i].height;
            if (opens && closes) inner = std::max(inner, c.height);
            const float lead = opens ? std::max(0.f, slice.above - above(c)) : 0.f;
            const float foot = closes ? slice.above + inner + cell.after : h;
            box_top += lead;
            extent = std::max(0.f, std::min(foot, h) - lead);
            start = opens, end = closes;
        }
        const auto rect = axes.map(cell.x, table_top + box_top, cell.width, extent, slot);
        if (!copy && (start || c.rowspan > 1)) anchor(out, c.content.id, rect);
        if (!banded && c.rowspan == 1) fill(out, rect, row.style->background);
        const bool faded = c.opacity < 1;
        if (faded) out.commands.push_back(open_opacity(c.opacity));
        const auto clear = [](const detail::BorderRule& r) { return r.size > 0 && (r.color >> 24) < 255; };
        // Collapsed borders lie over each other where they meet.
        const bool joined = !table.shared.empty() ||
                            (!clear(c.left) && !clear(c.right) && !clear(c.top) && !clear(c.bottom));
        const bool plain = c.rowspan == 1 && joined && !c.bg_image && !c.link && !c.shadows && !c.inner_shadows && !c.rounded &&
                           !c.ground && !(c.outline.size > 0);
        const auto ground = [&](bool flat) {
            const auto open = std::ranges::find(grounds, &c, &Ground::cell);
            if (open == grounds.end()) {
                grounds.push_back({&c, out.commands.size(), {cell.x, table_top + box_top, cell.width, extent}, start, end,
                                   cell.row, flat});
            } else {
                open->area.height = table_top + box_top + extent - open->area.y;
                open->closes = end;
            }
        };
        if (plain || axes.vertical()) {
            if (c.rowspan > 1) ground(true);
            else fill(out, rect, c.background);
            const float bottom = box_top + (c.fitted ? extent : h);
            const auto sides = [&](float from, float to) {
                if (c.left.size > from && c.left.size <= to)
                    rule(out, axes.map(cell.x, table_top + box_top, c.left.size, extent, slot), c.left);
                if (c.right.size > from && c.right.size <= to)
                    rule(out, axes.map(cell.x + cell.width - c.right.size, table_top + box_top, c.right.size, extent, slot), c.right);
            };
            // Of collapsed borders the wider ones run through where they meet.
            constexpr auto any = std::numeric_limits<float>::infinity();
            const float through = table.shared.empty() ? any : std::max(start ? c.top.size : 0.f, end ? c.bottom.size : 0.f);
            sides(0, through);
            if (start) rule(out, axes.map(cell.x, table_top + box_top, cell.width, c.top.size, slot), c.top);
            if (end) rule(out, axes.map(cell.x, table_top + bottom - c.bottom.size, cell.width, c.bottom.size, slot), c.bottom);
            sides(through, any);
        } else ground(false);
        float y = top + slice.above;
        const auto x = cell.x + c.padding.left + c.left.size;
        for (auto i = slice.first; i < slice.end; ++i) {
            const auto origin = axes.map(x, table_top + y, 0, 0, slot);
            for (const auto& original : cell.lines[i].commands) {
                if (out.commands.size() >= detail::scene_command_limit)
                    throw std::length_error("Table paint limit reached");
                auto& command = out.commands.emplace_back(original);
                translate_command(command, origin.x, origin.y);
                if (copy) command.text_node = command.source_begin = command.source_end = command.link = 0;
            }
            if (!copy) out.append(cell.lines[i], origin.x, origin.y);
            y += cell.lines[i].height;
        }
        if (faded) {
            Command close{};
            close.kind = CommandKind::OpacityEnd;
            out.commands.push_back(std::move(close));
        }
    }
}

void paint_grounds(TablePage& out, const std::vector<Ground>& grounds, const Axes& axes, float slot, float page,
                   const BoxNotes& note) {
    const BoxMap map = [&](float u, float v, float a, float t) { return axes.map(u, v, a, t, slot); };
    std::vector<Command> outlines;
    for (const auto& g : grounds) if (!g.flat)
        paint_outline(*g.cell, map, g.area, {true, true, g.opens, g.closes}, outlines);
    for (auto g = grounds.rbegin(); g != grounds.rend(); ++g) {
        std::vector<Command> box;
        const auto& c = *g->cell;
        const auto area = map(g->area.x, g->area.y, g->area.width, g->area.height);
        for (const auto color : {g->row, g->flat ? c.background : 0u})
            if (color >> 24 && area.width > 0 && area.height > 0) {
                auto& command = box.emplace_back();
                command.kind = CommandKind::Fill;
                command.box = area;
                command.color = color;
            }
        if (!g->flat)
            paint_box(c, {c.top, c.right, c.bottom, c.left}, map, g->area, {true, true, g->opens, g->closes}, page, box, note, false);
        out.commands.insert(out.commands.begin() + static_cast<std::ptrdiff_t>(g->at),
                            std::make_move_iterator(box.begin()), std::make_move_iterator(box.end()));
    }
    out.commands.insert(out.commands.end(), std::make_move_iterator(outlines.begin()),
                        std::make_move_iterator(outlines.end()));
    if (out.commands.size() > detail::scene_command_limit) throw std::length_error("Table paint limit reached");
    bound_opacity(out.commands, 0);
}

} // namespace

struct TablePager::Impl {
    const Table& table;
    TableTypesetter type;
    float height, inner, header = 0;
    float room;  // for the rows, as a cell sees it
    float x = 0, width = 0;  // the resolved table box (M3 A)
    std::size_t column_work = 0;
    std::vector<float> edges;
    std::vector<std::size_t> groups;
    std::vector<float> spares;  // what each row takes of the height of the table
    Group head, body, reusable;

    // Keep at most one costly row group across trials on this sheet.
    // Bound both the text work and empty/expanded cells. Recompute the
    // mutable split plan on reuse, including a possible shorter opening.
    void retire_body() noexcept {
        constexpr std::size_t limit = 4096;
        if (type.balancing && body.work > reusable.work && body.work <= limit) {
            std::size_t items = body.rows.size();
            for (const auto& row : body.rows) {
                items += row.cells.size();
                for (const auto& cell : row.cells) {
                    items += cell.lines.size();
                    for (const auto& line : cell.lines) items += line.commands.size();
                }
                if (items > limit) break;
            }
            if (items <= limit) {
                for (auto& row : body.rows) std::vector<Part>().swap(row.parts);
                reusable = std::move(body);
            }
        }
        body = {};
    }

    Impl(const Table& t, float limit, TableTypesetter callbacks, float most)
        : table(t), type(std::move(callbacks)), height(limit), inner(rows_room(t, limit)),
          room(rows_room(t, std::min(limit, most))) {
        if (table.rows.empty() || !(inner > 0)) throw Unplaceable("No room for table rows");
        const auto start = type.work();
        edges = columns(table, type, room, x, width);
        column_work = type.work() - start;
        groups.resize(table.rows.size());
        for (std::size_t i = 0; i < table.rows.size();) {
            const auto first = i;
            auto end = i ? i + 1 : std::max<std::size_t>(1, table.headers);
            for (; i < end; ++i) {
                groups.at(i) = first;
                for (const auto& c : table.rows[i].cells)
                    end = std::max(end, i + c.rowspan);
            }
        }
        if (t.height > 0 && t.rows.size() <= 1024) stretch();
        if (t.headers) {
            head = group(0);
            for (auto& row : head.rows) {
                split(row, inner);
                header += row.height + t.spacing_y;
            }
            if (!(header < inner) || head.end() == t.rows.size()) header = 0;
        }
    }

    // What a table is higher than its rows goes to those without a height
    // of their own, in proportion to their content.
    void stretch() {
        std::vector<float> heights;
        while (heights.size() < table.rows.size())
            for (const auto& row : group(heights.size()).rows) heights.push_back(row.height);
        const float rows = std::accumulate(heights.begin(), heights.end(), 0.f);
        const float spare = std::min(table.height, height) - rows - table.frame_top() - table.frame_bottom() -
                            (table.rows.size() + 1) * table.spacing_y;
        if (!(spare > 0)) return;
        const bool some = std::ranges::any_of(table.rows, [](const auto& row) { return !(row.height > 0); });
        float base = 0;
        for (std::size_t i = 0; i < heights.size(); ++i) {
            if (some && table.rows[i].height > 0) heights[i] = 0;
            base += heights[i];
        }
        for (auto& height : heights) height = base > 0 ? spare * height / base : spare / heights.size();
        spares = std::move(heights);
    }

    struct Spanning {
        const TableCell* cell;
        std::size_t row;
        float x, width;
        std::vector<LocalLine> lines;
        float before = 0;
    };

    // Give the lines of spanning cells to the rows they begin in. Rows that
    // share a line stay on one page; if they cannot, a line belongs to only
    // one row, and the last one can grow when earlier ones left gaps smaller
    // than the next whole line.
    bool place_spanning(Group& g, std::vector<Spanning>& spanning, bool share) {
        const auto count = g.rows.size();
        std::vector<char> joined(count);
        std::vector<std::vector<CellBox>> boxes;
        for (const auto& entry : spanning) {
            type.check();
            const auto& c = *entry.cell;
            const auto end = entry.row + c.rowspan;
            const auto text = line_height(entry.lines);
            float total = (c.rowspan - 1) * table.spacing_y;
            for (auto i = entry.row; i < end; ++i) total += g.rows.at(i).height;
            const auto slack = std::max(0.f, total - entry.before - text - below(c));
            float at = entry.before + (c.align == CellAlign::Bottom ? slack : c.align == CellAlign::Middle ? slack / 2 : 0.f);
            std::size_t line = 0;
            auto& out = boxes.emplace_back();
            for (auto i = entry.row; i < end; ++i) {
                auto& row = g.rows[i];
                const bool last = i + 1 == end;
                const float room = row.height + (last ? 0 : table.spacing_y);
                float y = share ? std::min(at, room) : std::min(std::max(0.f, at), row.height);
                CellBox box{&c, entry.x, entry.width, i == entry.row, last, y, last ? below(c) : 0.f, {},
                            table.rows[g.begin + entry.row].background};
                const auto first = line;
                while (line < entry.lines.size() &&
                       (last || (share ? y < room - .01f : y + entry.lines[line].height <= row.height)))
                    y += entry.lines[line++].height;
                box.lines.assign(entry.lines.begin() + std::ptrdiff_t(first), entry.lines.begin() + std::ptrdiff_t(line));
                if (last) row.height = std::max(row.height, y + box.after);
                at = line > first ? y - row.height - table.spacing_y : at - row.height - table.spacing_y;
                if (!last && line > first && y > row.height + .01f) joined[i] = true;
                out.push_back(std::move(box));
            }
        }
        if (share) {
            const float most = inner - header;
            for (std::size_t i = 0; i < count;) {
                float run = g.rows[i].height;
                bool divided = false;
                for (; joined[i] && i + 1 < count; ++i) {
                    run += table.spacing_y + g.rows[i + 1].height;
                    const auto &above = *g.rows[i].style, &below = *g.rows[i + 1].style;
                    divided |= above.force_after || above.column_after || below.force_before || below.column_before;
                    if (run > most || divided) return false;
                }
                ++i;
            }
        }
        for (std::size_t k = 0; k < spanning.size(); ++k)
            for (std::size_t i = 0; i < boxes[k].size(); ++i)
                g.rows[spanning[k].row + i].cells.push_back(std::move(boxes[k][i]));
        for (std::size_t i = 0; i < count; ++i) g.rows[i].joined = joined[i];
        return true;
    }

    // The lines of a cell, with its pictures low enough for a page, or for
    // the room that this table has. What stands around them in the cell is
    // known only from the lines, so they may be laid out twice. A picture
    // that would lose more than half of its height is left as it is.
    std::vector<LocalLine> cell_lines(const TableCell& c, float width) const {
        // The header is repeated above the row where it leaves enough.
        const float most = room - (header <= room / 2 ? header : 0.f) - above(c) - below(c);
        if (!(most > 0) || !std::isfinite(most)) return type.layout(c.content, width, std::numeric_limits<float>::infinity());
        auto lines = type.layout(c.content, width, most);
        float tallest = 0;
        for (const auto& line : lines) tallest = std::max(tallest, line.height);
        const float over = tallest - most;
        if (over > 0 && over < most / 2) lines = type.layout(c.content, width, most - over);
        return lines;
    }

    Group group(std::size_t first) {
        const auto start = type.work();
        Group g;
        g.begin = first;
        for (auto i = first; i < groups.size() && groups[i] == first; ++i) {
            auto& row = g.rows.emplace_back();
            row.style = &table.rows[i];
            row.height = row.style->height;
        }
        std::vector<Spanning> spanning;
        std::size_t expanded = 0;
        for (std::size_t i = 0; i < g.rows.size(); ++i) {
            auto& row = g.rows[i];
            type.check();
            for (const auto& c : row.style->cells) {
                expanded += c.rowspan;
                if (expanded > 65536) throw std::length_error("Table span expansion limit reached");
                const auto x_ltr = edges.at(c.column);
                const auto w = edges.at(c.column + c.colspan) - table.spacing_x - x_ltr;
                const auto cx = table.rtl ? (x + width - (x_ltr - x) - w) : x_ltr;
                std::vector<LocalLine> lines;
                const auto track = w - inset_x(c);
                if (track > 0) lines = cell_lines(c, track);
                else if (track == 0 && std::ranges::any_of(c.content.child_blocks, [](const Block& b) { return b.empty_height > 0; }))
                    lines = cell_lines(c, 1);
                else {
                    const auto blank = type.intrinsic(c.content, std::numeric_limits<float>::infinity());
                    if (w < inset_x(c) || blank.preferred > 0)
                        throw Unplaceable("No room inside table cell");
                }
                const auto min_height = above(c) + std::max(c.height, line_height(lines)) + below(c);
                if (!std::isfinite(min_height)) throw Unplaceable("Invalid table cell height");
                if (c.rowspan > 1) {
                    spanning.push_back({&c, i, cx, w, std::move(lines), above(c)});
                    continue;
                }
                row.height = std::max(row.height, min_height);
                row.cells.push_back({&c, cx, w, true, true, above(c), below(c), std::move(lines)});
            }
        }

        // Cells on the baseline move down to the lowest first line.
        for (std::size_t i = 0; i < g.rows.size(); ++i) {
            auto& row = g.rows[i];
            float line = 0;
            const auto visit = [&](const auto& use) {
                for (auto& c : row.cells) if (c.style->align == CellAlign::Baseline) use(c.lines, c.before);
                for (auto& c : spanning)
                    if (c.row == i && c.cell->align == CellAlign::Baseline) use(c.lines, c.before);
            };
            visit([&](const auto& lines, float before) { line = std::max(line, before + first_baseline(lines)); });
            visit([&](const auto& lines, float& before) {
                if (!lines.empty()) before = line - first_baseline(lines);
            });
            for (const auto& c : row.cells)
                row.height = std::max(row.height, c.before + line_height(c.lines) + c.after);
            if (line > 0) row.baseline = line;
            else for (const auto& c : row.cells)
                if (!c.lines.empty()) { row.baseline = c.before + first_baseline(c.lines); break; }
        }

        if (!spares.empty())
            for (std::size_t i = 0; i < g.rows.size(); ++i) g.rows[i].height += spares[first + i];

        // Reserve rows for spanning cells after measuring their neighbours.
        for (const auto& entry : spanning) {
            type.check();
            const auto& c = *entry.cell;
            const auto rows = std::span(g.rows).subspan(entry.row, c.rowspan);
            const auto need = entry.before + std::max(c.height, line_height(entry.lines)) + below(c);
            float total = (c.rowspan - 1) * table.spacing_y;
            for (const auto& row : rows) total += row.height;
            if (total < need) for (auto& row : rows) row.height += (need - total) / c.rowspan;
        }
        if (!place_spanning(g, spanning, true)) place_spanning(g, spanning, false);
        for (auto& row : g.rows) {
            std::sort(row.cells.begin(), row.cells.end(), [](const auto& a, const auto& b) {
                return a.style->column < b.style->column;
            });
            if (!std::isfinite(row.height)) throw Unplaceable("Invalid table row height");
        }
        g.work = type.work() - start;
        return g;
    }

    // Take a shorter first slot only for an already divisible body row.
    // Every non-empty cell must be able to start with its requested number
    // of lines. On a fresh page a row may relax orphans to ensure progress.
    bool can_start(const RowBox& r, float room) const {
        if (r.parts.size() < 2 || !(room > 0 && room < r.parts.front().height)) return false;
        for (const auto& c : r.cells) {
            const auto count = std::min(c.lines.size(), c.style->content.orphans);
            float h = (c.start ? above(*c.style) : 0.f) + (count == c.lines.size() ? c.after : 0.f);
            for (std::size_t i = 0; i < count; ++i) h += c.lines[i].height;
            if (h > room) return false;
        }
        return true;
    }

    void split(RowBox& row, float budget, float opening = 0) const {
        row.parts.clear();
        row.opening = opening;
        if (row.height <= budget) {
            auto& part = row.parts.emplace_back();
            part.height = row.height;
            for (const auto& c : row.cells) {
                const auto gap = std::max(0.f, row.height - c.before - c.after - content_height(c));
                const auto offset = !c.start || !c.end ? 0.f : c.style->align == CellAlign::Bottom ? gap :
                                    c.style->align == CellAlign::Middle ? gap / 2 : 0.f;
                part.cells.push_back({0, c.lines.size(), c.before + offset});
            }
            return;
        }
        std::vector<std::size_t> consumed(row.cells.size());
        bool pending = true;
        while (pending) {
            type.check();
            if (row.parts.size() >= 65535 || (row.parts.size() + 1) * row.cells.size() > 1048576)
                throw std::length_error("Table row fragment limit reached");
            const auto limit = row.parts.empty() && opening > 0 ? opening : budget;
            auto& part = row.parts.emplace_back();
            bool progress = false;
            pending = false;
            for (std::size_t i = 0; i < row.cells.size(); ++i) {
                const auto& c = row.cells[i];
                auto& at = consumed[i];
                const auto first = at;
                const float top = row.parts.size() == 1 && c.start ? above(*c.style) : 0.f;
                float y = top;
                while (at < c.lines.size()) {
                    const auto next = y + c.lines[at].height;
                    if (next + (at + 1 == c.lines.size() ? c.after : 0.f) > limit) break;
                    y = next;
                    ++at;
                }
                if (at < c.lines.size() && c.lines.size() - at < c.style->content.widows) {
                    const auto keep = row.parts.size() == 1 ? c.style->content.orphans : 1;
                    const auto desired = std::min(c.style->content.widows, c.lines.size());
                    const auto stop = std::max(first + keep, c.lines.size() - desired);
                    while (at > stop) y -= c.lines[--at].height;
                }
                progress |= at > first;
                pending |= at < c.lines.size();
                part.height = std::max(part.height, y);
                part.cells.push_back({first, at, top});
            }
            if (pending && !progress) throw Unplaceable("A table line cannot fit on a page");
            if (!pending) {
                for (std::size_t i = 0; i < row.cells.size(); ++i) {
                    const auto& c = row.cells[i];
                    const auto& s = part.cells[i];
                    float y = s.above + c.after;
                    for (auto k = s.first; k < s.end; ++k) y += c.lines[k].height;
                    part.height = std::max(part.height, y);
                }
                // A CSS minimum taller than the page must not create an
                // unbounded sequence of empty continuation rows.
                if (row.parts.size() == 1) part.height = std::max(part.height, budget);
            }
            if (part.height > limit) throw Unplaceable("Table cell insets exceed page");
        }
        // Align inside the row as a whole. Pack backwards to find the latest
        // possible start, then flow forward from the requested position. This
        // also handles a shorter column that itself spans several pages.
        float total = 0;
        for (const auto& part : row.parts) total += part.height;
        for (std::size_t i = 0; i < row.cells.size(); ++i) {
            const auto& c = row.cells[i];
            if (c.lines.empty() || c.style->align == CellAlign::Top || c.style->align == CellAlign::Baseline) continue;
            const auto text = content_height(c);
            const auto start = c.start ? above(*c.style) : 0.f;
            const auto free = std::max(0.f, total - start - text - c.after);
            const auto desired = c.style->rowspan > 1 ? c.before :
                start + (c.style->align == CellAlign::Bottom ? free : free / 2);
            if (desired <= start) continue;
            auto pending = c.lines.size();
            float base = total, latest = 0;
            for (auto j = row.parts.size(); j && pending;) {
                const auto& part = row.parts[--j];
                base -= part.height;
                float y = part.height - (j + 1 == row.parts.size() ? c.after : 0.f);
                while (pending && y - c.lines[pending - 1].height >= (j ? 0.f : start))
                    y -= c.lines[--pending].height;
                latest = base + y;
            }
            if (pending) continue;
            std::vector<Slice> placed(row.parts.size());
            const auto target = std::min(desired, latest);
            std::size_t line = 0;
            float top = 0;
            for (std::size_t j = 0; j < row.parts.size(); ++j) {
                const auto h = row.parts[j].height;
                const auto limit = h - (j + 1 == row.parts.size() ? c.after : 0.f);
                const auto inset = std::max(j ? 0.f : start, target - top);
                const auto first = line;
                float y = inset;
                while (line < c.lines.size() && y + c.lines[line].height <= limit)
                    y += c.lines[line++].height;
                placed[j] = {first, line, inset};
                top += h;
            }
            if (line == c.lines.size())
                for (std::size_t j = 0; j < row.parts.size(); ++j) row.parts[j].cells[i] = placed[j];
        }
    }

    RowBox& row_at(std::size_t i) {
        if (i < head.end()) return head.rows.at(i);
        if (i < body.begin || i >= body.end()) {
            const auto start = groups.at(i);
            if (!reusable.rows.empty() && start == reusable.begin) {
                body = std::exchange(reusable, Group{});
            } else {
                retire_body();
                body = group(start);
            }
            for (auto& row : body.rows) {
                float minimum = 0;
                for (const auto& c : row.cells) {
                    float line = 0;
                    for (const auto& l : c.lines) line = std::max(line, l.height);
                    minimum = std::max(minimum, (c.start ? above(*c.style) : 0.f) + line + c.after);
                }
                row.repeat = header > 0 && minimum <= inner - header;
                split(row, inner - (row.repeat ? header : 0.f));
            }
        }
        return body.rows.at(i - body.begin);
    }

    void restore_opening(TablePosition at) {
        if (!at.opening) return;
        auto& row = row_at(at.row);
        if (!at.part || at.row < head.end() || !can_start(row, at.opening))
            throw std::invalid_argument("Invalid opening table fragment");
        split(row, inner - (row.repeat ? header : 0.f), at.opening);
    }

    TablePage page(TablePosition at, float available, bool fresh, bool shortened,
                   const Axes& axes, float table_top, float slot) {
        TablePage out;
        // A shortened column may be too small even for the border
        // spacing. Never signal progress by returning the incoming row.
        if (!(available >= 2 * table.spacing_y + table.frame_top())) {
            if (fresh && !shortened) throw Unplaceable("Table spacing exceeds page");
            return out;
        }
        const bool continued = at.started();
        auto& first = row_at(at.row);
        if (first.opening != at.opening) restore_opening(at);
        const bool repeat = continued && first.repeat;
        const auto gap = table.spacing_y;
        const float top = continued ? 0.f : table.frame_top();
        float y = top + gap + (repeat ? header : 0.f);
        // Avoid leaving a heading at the bottom of an occupied page when
        // the next page has room for the header and a body fragment.
        if (!continued && header && (!fresh || shortened)) {
            const auto& next = row_at(head.end());
            const auto min_height = top + header + next.parts.front().height + 2 * gap;
            if (min_height > available && !can_start(next, available - top - header - 2 * gap)) return out;
        }

        std::vector<Ground> grounds;
        if (repeat) {
            float v = gap;
            for (const auto& r : head.rows) {
                paint(out, grounds, table, x, width, r, 0, v, table_top, true, true, axes, slot);
                v += r.height + gap;
            }
        }
        bool any = false, shared = false;
        while (at.row < table.rows.size()) {
            type.check();
            const float closing = at.row + 1 == table.rows.size() ? table.frame_bottom() : 0.f;
            if (any && y + gap + closing >= available) break;
            auto& r = row_at(at.row);
            if (!at.part && (r.style->force_before || r.style->column_before) && std::isfinite(height) && (any || !fresh)) break;
            const auto room = available - y - gap - closing;
            if (!at.part && at.row >= head.end() && can_start(r, room))
                split(r, inner - (r.repeat ? header : 0.f), room);
            const auto& part = r.parts.at(at.part);
            if (part.height > room) break;
            // The rows that share a line go together where they can.
            if (r.joined && !shared && (any || !fresh || shortened)) {
                float run = r.height;
                const auto& rows = at.row < head.end() ? head : body;
                for (auto i = at.row; i + 1 < rows.end() && rows.rows[i - rows.begin].joined; ++i)
                    run += gap + rows.rows[i + 1 - rows.begin].height;
                if (run > room) break;
            }
            const bool crossed = std::exchange(shared, r.joined);
            if (at.row && !at.part && !crossed && !std::isfinite(height)) {
                const bool forced = r.style->force_before || table.rows[at.row - 1].force_after;
                const bool joined = groups[at.row] == groups[at.row - 1] || (table.headers && at.row == table.headers);
                out.rows.emplace_back(y, forced ? FragmentationRule::Force
                                        : joined ? FragmentationRule::Avoid : FragmentationRule::Allow);
            }
            if (!at.part) {
                if (!at.row) out.work += column_work;
                if (at.row < head.end()) {
                    if (!at.row) out.work += head.work;
                } else if (at.row == body.begin) out.work += body.work;
            }
            const bool end = at.part + 1 == r.parts.size();
            if (!at.row && !at.part && r.baseline >= 0) out.baseline = y + r.baseline;
            paint(out, grounds, table, x, width, r, at.part, y, table_top, false, end && at.row + 1 < table.rows.size(), axes, slot);
            any = true;
            y += part.height + gap;
            if (!end) { ++at.part; at.opening = r.opening; break; }
            at = {at.row + 1, 0};
            if ((r.style->force_after || r.style->column_after) && std::isfinite(height)) break;
        }
        if (!any) {
            if (fresh && !shortened) throw Unplaceable("No table row fits a fresh page");
            return {};
        }
        paint_grounds(out, grounds, axes, slot, height, type.note);
        out.next = at;
        const bool complete = at.row == table.rows.size();
        if (complete) y += table.frame_bottom();
        out.height = y;
        if (table.paints() || table.frame.any()) {
            const BoxMap map = [&](float u, float v, float a, float t) { return axes.map(u, v, a, t, slot); };
            const SplitSides sides{true, true, !continued, complete};
            std::vector<Command> box;
            if (table.opacity < 1) box.push_back(open_opacity(table.opacity));
            paint_box(table, table.frame, map, {x, table_top, width, y}, sides, height, box, type.note);
            out.commands.insert(out.commands.begin(), std::make_move_iterator(box.begin()),
                                std::make_move_iterator(box.end()));
            if (table.opacity < 1) close_opacity(out.commands, 0);
        }
        // Columns meet a page's edge only by rounding; more than that is panned.
        const float left = table.x - (table.room - table.width) * table.align;
        if (table.room > 0 && width > table.room + .5f) {
            const auto id = wrap_scroll_region(out.commands, axes.map(left, table_top, table.room, y, slot), width);
            for (auto& link : out.links) if (!link.scroll_region) link.scroll_region = id;
            for (auto& media : out.media) if (!media.scroll_region) media.scroll_region = id;
        }
        return out;
    }

    TableProgress progress(TablePosition at) {
        if (at.row >= table.rows.size()) throw std::invalid_argument("Invalid table continuation row");
        type.check();
        const auto begin = groups[at.row];
        restore_opening(at);
        TableProgress result{begin, {}};
        // An interrupted group can have a different source offset per
        // column. A single "last painted byte" loses this information.

        if (begin < at.row || at.part) {
            for (auto i = begin; i <= at.row; ++i) {
                const auto& r = row_at(i);
                if (i == at.row && at.part >= r.parts.size())
                    throw std::invalid_argument("Invalid table continuation fragment");
                const auto limit = i == at.row ? at.part : r.parts.size();
                for (std::size_t p = 0; p < limit; ++p) {
                    for (std::size_t k = 0; k < r.cells.size(); ++k) {
                        const auto& slice = r.parts[p].cells[k];
                        for (auto l = slice.first; l < slice.end; ++l)
                            for (const auto& c : r.cells[k].lines[l].commands)
                                if (c.text_node) result.offsets[c.text_node] = c.source_end;
                    }
                }
            }
        }
        return result;
    }
};

TablePager::TablePager(const Table& table, float height, TableTypesetter type, float room)
    : impl_(std::make_unique<Impl>(table, height, std::move(type), room)) {}
TablePager::~TablePager() = default;
bool TablePager::owns(const Table& table) const noexcept { return &impl_->table == &table; }
float TablePager::x() const noexcept { return impl_->x; }
float TablePager::width() const noexcept { return impl_->width; }
std::size_t TablePager::rewind_body() noexcept {
    impl_->retire_body();
    return impl_->column_work + impl_->head.work;
}
void TablePager::end_trials() noexcept { impl_->reusable = {}; }
TablePage TablePager::page(TablePosition at, float available, bool fresh, bool shortened,
                           const Axes& axes, float top, float slot) {
    return impl_->page(at, available, fresh, shortened, axes, top, slot);
}
TableProgress TablePager::progress(TablePosition at) { return impl_->progress(at); }

CellWidths table_intrinsic(const Table& t, const TableTypesetter& type, float room) {
    if (!t.columns) throw Unplaceable("No space for table columns");
    const auto tracks = measure_tracks(t, type, rows_room(t, room));
    if (!t.flex.empty()) {
        CellWidths out;
        const auto items = flex_items(t, tracks);
        for (std::size_t i = 0; i < items.size(); ++i) {
            const float least = float(t.flex[i].space ? items[i].base : items[i].least);
            out.indivisible += t.flex[i].space ? least : float(std::min(items[i].least, std::max(tracks[i].floor, 0.)));
            out.minimum += least;
            // Unlike its basis, an item's max-content share is never less than its content.
            out.preferred += t.flex[i].space ? least
                : float(std::clamp(std::max(t.flex[i].grow > 0 ? tracks[i].preferred : 0., items[i].base),
                                   items[i].least, items[i].most));
        }
        return out;
    }
    const auto spacing = t.around();
    double floor = spacing, minimum = spacing, preferred = spacing;
    for (const auto& tr : tracks) {
        floor += tr.floor;
        minimum += std::max(tr.floor, tr.minimum);
        preferred += std::max({tr.floor, tr.minimum, tr.preferred, tr.requested});
    }
    if (t.caption) {
        const auto& c = *t.caption;
        const auto least = c.content.start + c.content.end + type.intrinsic(c, std::numeric_limits<float>::infinity()).minimum;
        minimum = std::max(minimum, double(least));
        preferred = std::max(preferred, double(least));
    }
    if (t.requested_width > 0) preferred = std::max(minimum, static_cast<double>(t.requested_width));
    if (t.scrolls) floor = minimum = 0, preferred = std::min(preferred, double(t.planned));
    return {static_cast<float>(floor), static_cast<float>(minimum), static_cast<float>(preferred)};
}

} // namespace bookcore::html::typeset
