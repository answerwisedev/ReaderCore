#include "html_flow_table.h"
#include "html_scene_limits.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>
#include <stdexcept>
#include <utility>

namespace bookcore::html::flow {
namespace {

float inset_x(const TableCell& c) {
    return c.padding.horizontal() + c.left.size + c.right.size;
}

float above(const TableCell& c) { return c.padding.top + c.top.size; }
float below(const TableCell& c) { return c.padding.bottom + c.bottom.size; }

struct Track {
    double floor = 0, minimum = 0, preferred = 0, requested = -1;
};

// Content widths are constrained by unbreakable runs. In a narrow viewport
// reduce those runs down towards the cell insets and wrap at graphemes.
std::vector<float> columns(const Table& t, const TableTypesetter& type) {
    const auto space = t.width - (t.columns + 1) * t.spacing_x;
    if (!t.columns || !(space > 0 && std::isfinite(space)))
        throw std::length_error("No space for table columns");
    std::vector<Track> tracks(t.columns);
    for (std::size_t i = 0; i < t.widths.size(); ++i) tracks.at(i).requested = t.widths[i];

    struct Span { const TableCell* cell; CellWidths widths; bool requested; };
    std::vector<Span> spans;
    for (const auto& row : t.rows) {
        type.check();
        const bool first = &row == &t.rows.front();
        for (const auto& c : row.cells) {
            const auto w = t.fixed ? CellWidths{} : type.intrinsic(c.content);
            const bool request = c.width >= 0 && (!t.fixed || first);
            if (c.colspan > 1) {
                spans.push_back({&c, w, request});
                continue;
            }
            auto& tr = tracks.at(c.column);
            const double inset = inset_x(c);
            tr.floor = std::max(tr.floor, inset + w.indivisible);
            tr.minimum = std::max(tr.minimum, inset + w.minimum);
            tr.preferred = std::max(tr.preferred, inset + w.preferred);
            if (request && (!t.fixed || tr.requested < 0))
                tr.requested = std::max(tr.requested, inset + c.width);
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

    std::vector<double> sizes;
    for (const auto& tr : tracks) sizes.push_back(tr.floor);
    double left = space - std::accumulate(sizes.begin(), sizes.end(), 0.);
    if (!(left >= 0)) throw std::length_error("Unbreakable table content exceeds available width");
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
    if (t.fixed && free) {
        // An oversubscribed first row still needs a content area in every
        // automatic column. Scale author hints and the shared remainder together.
        double requested = 0;
        for (const auto& tr : tracks) requested += std::max(0., tr.requested - tr.floor);
        if (requested >= left) {
            for (auto& tr : tracks)
                if (tr.requested < 0) tr.requested = tr.floor + left / t.columns;
        }
    }
    grow([](const Track& tr) { return tr.requested; });
    grow([](const Track& tr) { return tr.requested < 0 ? tr.preferred : 0.; });
    // Extra room in automatic layout follows the relative max-content
    // contributions of unconstrained columns. Fixed tracks share evenly.
    double weight = 0;
    if (!t.fixed) for (const auto& tr : tracks)
        if (!free || tr.requested < 0) weight += tr.preferred;
    double x = t.x + t.spacing_x;
    std::vector<float> edges{static_cast<float>(x)};
    for (std::size_t i = 0; i < t.columns; ++i) {
        if (!free || tracks[i].requested < 0)
            sizes[i] += weight > 0 ? left * tracks[i].preferred / weight : left / (free ? free : t.columns);
        x += sizes[i] + t.spacing_x;
        edges.push_back(static_cast<float>(x));
    }
    edges.back() = t.x + t.width;
    return edges;
}

struct CellBox {
    const TableCell* style;
    float x, width;
    bool start, end;
    float before = 0, after = 0;
    std::vector<LocalLine> lines;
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
    float height = 0;
    std::vector<CellBox> cells;
    std::vector<Part> parts;
    bool repeat = false;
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

void anchor(TablePage& out, const std::string& id, Box box) {
    if (!id.empty()) out.anchors.emplace_back(id, box);
}

void paint(TablePage& out, const Table& table, const RowBox& row, std::size_t index,
           float top, float table_top, bool copy, bool next_row, const Axes& axes, float slot) {
    const auto& part = row.parts.at(index);
    const auto h = part.height;
    const auto bounds = axes.map(table.x + table.spacing_x, table_top + top,
                                 table.width - 2 * table.spacing_x, h, slot);
    if (!copy && !index) anchor(out, row.style->id, bounds);
    fill(out, bounds, row.style->background);
    for (std::size_t k = 0; k < row.cells.size(); ++k) {
        const auto& cell = row.cells[k];
        const auto& c = *cell.style;
        const bool start = cell.start && !index;
        const bool end = cell.end && index + 1 == row.parts.size();
        const auto extent = h + (!cell.end && next_row ? table.spacing_y : 0);
        const auto rect = axes.map(cell.x, table_top + top, cell.width, extent, slot);
        if (!copy && (start || c.rowspan > 1)) anchor(out, c.content.id, rect);
        fill(out, rect, c.background);
        fill(out, axes.map(cell.x, table_top + top, c.left.size, extent, slot), c.left.color);
        fill(out, axes.map(cell.x + cell.width - c.right.size, table_top + top, c.right.size, extent, slot),
             c.right.color);
        if (start) fill(out, axes.map(cell.x, table_top + top, cell.width, c.top.size, slot), c.top.color);
        if (end) fill(out, axes.map(cell.x, table_top + top + h - c.bottom.size, cell.width, c.bottom.size, slot),
                      c.bottom.color);
        const auto& slice = part.cells.at(k);
        float y = top + slice.above;
        const auto x = cell.x + c.padding.left + c.left.size;
        for (auto i = slice.first; i < slice.end; ++i) {
            const auto origin = axes.map(x, table_top + y, 0, 0, slot);
            for (const auto& original : cell.lines[i].commands) {
                if (out.commands.size() >= detail::scene_command_limit)
                    throw std::length_error("Table paint limit reached");
                auto& command = out.commands.emplace_back(original);
                translate_flow_command(command, origin.x, origin.y);
                if (copy) command.text_node = command.source_begin = command.source_end = 0;
            }
            y += cell.lines[i].height;
        }
    }
}

} // namespace

struct TablePager::Impl {
    const Table& table;
    TableTypesetter type;
    float height, inner, header = 0;
    std::size_t column_work = 0;
    std::vector<float> edges;
    std::vector<std::size_t> groups;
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

    Impl(const Table& t, float limit, TableTypesetter callbacks)
        : table(t), type(std::move(callbacks)), height(limit), inner(limit - 2 * t.spacing_y) {
        if (table.rows.empty() || !(inner > 0)) throw std::length_error("No room for table rows");
        const auto start = type.work();
        edges = columns(table, type);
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
        if (t.headers) {
            head = group(0);
            for (auto& row : head.rows) {
                split(row, inner);
                header += row.height + t.spacing_y;
            }
            if (!(header < inner) || head.end() == t.rows.size()) header = 0;
        }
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
        struct Spanning {
            const TableCell* cell;
            std::size_t row;
            float x, width;
            std::vector<LocalLine> lines;
        };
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
                const auto x = table.rtl ? (table.x + table.width - (x_ltr - table.x) - w) : x_ltr;
                std::vector<LocalLine> lines;
                if (w > inset_x(c)) lines = type.layout(c.content, w - inset_x(c));
                else {
                    const auto blank = type.intrinsic(c.content);
                    if (w < inset_x(c) || blank.preferred > 0)
                        throw std::length_error("No room inside table cell");
                }
                const auto min_height = above(c) + std::max(c.height, line_height(lines)) + below(c);
                if (!std::isfinite(min_height)) throw std::length_error("Invalid table cell height");
                if (c.rowspan > 1) {
                    spanning.push_back({&c, i, x, w, std::move(lines)});
                    continue;
                }
                row.height = std::max(row.height, min_height);
                row.cells.push_back({&c, x, w, true, true, above(c), below(c), std::move(lines)});
            }
        }

        // Reserve rows for spanning cells after measuring their neighbours.
        // A line belongs to only one row. The last track can grow if earlier
        // tracks left gaps smaller than the next whole line.
        for (auto& entry : spanning) {
            type.check();
            const auto& c = *entry.cell;
            const auto end = entry.row + c.rowspan;
            const auto text = line_height(entry.lines);
            const auto need = above(c) + std::max(c.height, text) + below(c);
            float total = 0;
            for (auto i = entry.row; i < end; ++i) total += g.rows.at(i).height;
            if (total < need) {
                const auto add = (need - total) / c.rowspan;
                for (auto i = entry.row; i < end; ++i) g.rows[i].height += add;
                total = need;
            }
            const auto slack = std::max(0.f, total - above(c) - text - below(c));
            float indent = above(c) + (c.align == CellAlign::Bottom ? slack :
                                      c.align == CellAlign::Middle ? slack / 2 : 0.f);
            std::size_t line = 0;
            for (auto i = entry.row; i < end; ++i) {
                auto& row = g.rows[i];
                const bool last = i + 1 == end;
                const auto used = std::min(row.height, indent);
                indent -= used;
                CellBox box{&c, entry.x, entry.width, i == entry.row, last, used, last ? below(c) : 0.f, {}};
                float y = used;
                while (line < entry.lines.size() && (last || y + entry.lines[line].height <= row.height)) {
                    y += entry.lines[line].height;
                    box.lines.push_back(std::move(entry.lines[line++]));
                }
                row.height = std::max(row.height, y + box.after);
                row.cells.push_back(std::move(box));
            }
        }
        for (auto& row : g.rows) {
            std::sort(row.cells.begin(), row.cells.end(), [](const auto& a, const auto& b) {
                return a.style->column < b.style->column;
            });
            if (!std::isfinite(row.height)) throw std::length_error("Invalid table row height");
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
                const auto gap = std::max(0.f, row.height - c.before - c.after - line_height(c.lines));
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
            if (pending && !progress) throw std::length_error("A table line cannot fit on a page");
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
            if (part.height > limit) throw std::length_error("Table cell insets exceed page");
        }
        // Align inside the row as a whole. Pack backwards to find the latest
        // possible start, then flow forward from the requested position. This
        // also handles a shorter column that itself spans several pages.
        float total = 0;
        for (const auto& part : row.parts) total += part.height;
        for (std::size_t i = 0; i < row.cells.size(); ++i) {
            const auto& c = row.cells[i];
            if (c.lines.empty() || c.style->align == CellAlign::Top) continue;
            const auto text = line_height(c.lines);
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
        if (!(available >= 2 * table.spacing_y)) {
            if (fresh && !shortened) throw std::length_error("Table spacing exceeds page");
            return out;
        }
        const bool continued = at.started();
        auto& first = row_at(at.row);
        if (first.opening != at.opening) restore_opening(at);
        const bool repeat = continued && first.repeat;
        const auto gap = table.spacing_y;
        float y = gap + (repeat ? header : 0.f);
        // Avoid leaving a heading at the bottom of an occupied page when
        // the next page has room for the header and a body fragment.
        if (!continued && header && (!fresh || shortened)) {
            const auto& next = row_at(head.end());
            const auto min_height = header + next.parts.front().height + 2 * gap;
            if (min_height > available && !can_start(next, available - header - 2 * gap)) return out;
        }

        if (table.background >> 24) out.commands.emplace_back();
        if (repeat) {
            float v = gap;
            for (const auto& r : head.rows) {
                paint(out, table, r, 0, v, table_top, true, true, axes, slot);
                v += r.height + gap;
            }
        }
        bool any = false;
        while (at.row < table.rows.size()) {
            type.check();
            if (any && y + gap >= available) break;
            auto& r = row_at(at.row);
            if (!at.part && (r.style->force_before || r.style->column_before) && std::isfinite(height) && (any || !fresh)) break;
            const auto room = available - y - gap;
            if (!at.part && at.row >= head.end() && can_start(r, room))
                split(r, inner - (r.repeat ? header : 0.f), room);
            const auto& part = r.parts.at(at.part);
            if (part.height > room) break;
            if (!at.part) {
                if (!at.row) out.work += column_work;
                if (at.row < head.end()) {
                    if (!at.row) out.work += head.work;
                } else if (at.row == body.begin) out.work += body.work;
            }
            const bool end = at.part + 1 == r.parts.size();
            paint(out, table, r, at.part, y, table_top, false, end && at.row + 1 < table.rows.size(), axes, slot);
            any = true;
            y += part.height + gap;
            if (!end) { ++at.part; at.opening = r.opening; break; }
            at = {at.row + 1, 0};
            if ((r.style->force_after || r.style->column_after) && std::isfinite(height)) break;
        }
        if (!any) {
            if (fresh && !shortened) throw std::length_error("No table row fits a fresh page");
            return {};
        }
        out.next = at;
        out.height = y;
        if (table.background >> 24) {
            auto& c = out.commands.front();
            c.kind = CommandKind::Fill;
            c.box = axes.map(table.x, table_top, table.width, y, slot);
            c.color = table.background;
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

TablePager::TablePager(const Table& table, float height, TableTypesetter type)
    : impl_(std::make_unique<Impl>(table, height, std::move(type))) {}
TablePager::~TablePager() = default;
bool TablePager::owns(const Table& table) const noexcept { return &impl_->table == &table; }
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

} // namespace bookcore::html::flow
