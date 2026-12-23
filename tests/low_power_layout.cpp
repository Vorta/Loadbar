// The low-power mark of a processor (Processor::low_power) in the CPU grid. The Linux telemetry
// sets the mark; the Windows telemetry sets none. In a class group of a hybrid CPU, the unmarked
// processors take the first cells and the marked processors take the last cells of the rows of
// the group. The free cells are between the two parts, and the rows stay the same.
#include "model/geometry.hpp"
#include "model/layout.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <stdexcept>
#include <utility>
#include <vector>

namespace {
using loadbar::Box;
using loadbar::Edge;
using loadbar::Layout;
using loadbar::Processor;
using loadbar::Settings;

void require(bool value, const char *message) {
    if (!value) {
        throw std::runtime_error(message);
    }
}
bool near(float a, float b) {
    return std::abs(a - b) < 0.01F;
}
constexpr std::array kEdges{Edge::top, Edge::bottom, Edge::left, Edge::right};

// A hybrid CPU: P-cores with two threads (class 1), then low-power E-cores and E-cores with one
// thread (class 0). The low-power E-cores have the lower core numbers, so the layout must move
// them to the end of their group.
std::vector<Processor> hybrid(unsigned performance_cores, unsigned efficient, unsigned low_power) {
    std::vector<Processor> result;
    unsigned number = 0, core = 0;
    const auto add = [&](unsigned efficiency, bool marked) {
        Processor processor{{number / 64, number % 64}, core, true, {}, efficiency};
        processor.low_power = marked;
        result.push_back(processor);
        ++number;
    };
    for (unsigned i = 0; i < performance_cores; ++i, ++core) {
        add(1, false);
        add(1, false);
    }
    for (unsigned i = 0; i < low_power; ++i, ++core) {
        add(0, true);
    }
    for (unsigned i = 0; i < efficient; ++i, ++core) {
        add(0, false);
    }
    return result;
}
std::vector<Processor> unmarked(std::vector<Processor> processors) {
    for (auto &processor : processors) {
        processor.low_power = false;
    }
    return processors;
}
// A tile in the frame of the grid: `start` and `end` along a row (the reading direction of the
// columns), `across` the position of the row. Row 0 of the grid has the smallest `across`. On a
// right bar the rows go from the right to the left and the columns from the top down. On a left
// bar the rows go from the left to the right and the columns from the bottom up.
struct Frame {
    float start{}, end{}, across{};
};
Frame frame(const Box &box, Edge edge) {
    switch (edge) {
    case Edge::right:
        return {box.y, box.y + box.height, -(box.x + box.width)};
    case Edge::left:
        return {-(box.y + box.height), -box.y, box.x};
    default:
        return {box.x, box.x + box.width, box.y};
    }
}
Layout layout_of(const std::vector<Processor> &processors, Edge edge, bool squares,
                 float text_scale) {
    Settings settings{.always_show_readout = false};
    settings.cpu_squares = squares;
    const bool along_x = loadbar::horizontal(edge);
    const float length = 1400;
    const auto minimum = static_cast<float>(
        loadbar::minimum_thickness(length, 4096, edge, processors, text_scale, settings, 2));
    const float thickness = std::max(40.0F * text_scale, minimum);
    return loadbar::make_layout(along_x ? length : thickness, along_x ? thickness : length, edge,
                                processors, text_scale, settings, 2);
}
// Checks the cell of each tile of the second group (class 0) against the rule, and returns the
// number of free cells. The first row of the P group is full, so it gives the number of P
// columns; the second group has twice as many.
int check_second_group(const std::vector<Processor> &processors, Edge edge, bool squares,
                       float text_scale) {
    const auto layout = layout_of(processors, edge, squares, text_scale);
    require(layout.fits && layout.cores.size() == processors.size(),
            "The marked topology fits and shows each logical processor");
    std::vector<Frame> large, small;
    std::vector<std::size_t> order;
    for (const auto &core : layout.cores) {
        const auto tile = frame(core.label, edge);
        if (processors[core.processor].efficiency_class == 1U) {
            large.push_back(tile);
        } else {
            small.push_back(tile);
            order.push_back(core.processor);
        }
    }
    const auto first_row = std::ranges::min(large, {}, &Frame::across).across;
    const auto columns = 2 * static_cast<int>(std::ranges::count_if(large, [&](const Frame &tile) {
                             return near(tile.across, first_row);
                         }));
    const float row_start = std::ranges::min(large, {}, &Frame::start).start;
    const float row_end = std::ranges::max(large, {}, &Frame::end).end;
    const float width = small.front().end - small.front().start;
    const float gap = columns > 1 ? (row_end - row_start - static_cast<float>(columns) * width) /
                                        static_cast<float>(columns - 1)
                                  : 0;
    std::vector<float> rows;
    for (const auto &tile : small) {
        require(tile.across > first_row && near(tile.end - tile.start, width),
                "The small tiles are below the P rows and have one size");
        if (std::ranges::none_of(rows, [&](float row) { return near(row, tile.across); })) {
            rows.push_back(tile.across);
        }
    }
    std::ranges::sort(rows);
    const auto count = static_cast<int>(small.size());
    const auto marked = static_cast<int>(std::ranges::count_if(
        order, [&](std::size_t index) { return processors[index].low_power; }));
    require(static_cast<int>(rows.size()) == (count + columns - 1) / columns,
            "The marks add no row to the second group");
    const int cells = static_cast<int>(rows.size()) * columns;
    // The expected cell of each processor: the unmarked ones in the order of their cores from
    // cell 0, the marked ones in that order in the last cells.
    std::vector<std::size_t> sorted = order;
    std::ranges::sort(sorted, {}, [&](std::size_t index) {
        return std::pair{processors[index].low_power, processors[index].core};
    });
    for (std::size_t i = 0; i < small.size(); ++i) {
        const auto &tile = small[i];
        const auto row =
            std::ranges::find_if(rows, [&](float value) { return near(value, tile.across); }) -
            rows.begin();
        const float position = (tile.start - row_start) / (width + gap);
        const auto column = static_cast<int>(std::lround(position));
        require(near(tile.start, row_start + static_cast<float>(column) * (width + gap)) &&
                    column >= 0 && column < columns,
                "Each small tile is on a column of the grid");
        const auto rank = static_cast<int>(std::ranges::find(sorted, order[i]) - sorted.begin());
        const int expected = rank < count - marked ? rank : cells - (count - rank);
        require(static_cast<int>(row) * columns + column == expected,
                "The E tiles take the first cells and the low-power tiles the last cells");
    }
    if (marked != 0) {
        const auto last = std::ranges::max(small, {}, &Frame::end);
        require(near(last.end, row_end), "The last low-power tile ends at the end of the row");
    }
    if (marked != count) {
        const auto first = std::ranges::min(small, {}, &Frame::start);
        require(near(first.start, row_start), "The first E tile is at the start of the row");
    }
    // The P tiles and the thickness do not change with the marks.
    const auto plain = unmarked(processors);
    const auto reference = layout_of(plain, edge, squares, text_scale);
    Settings settings{.always_show_readout = false};
    settings.cpu_squares = squares;
    require(loadbar::minimum_thickness(1400, 4096, edge, processors, text_scale, settings, 2) ==
                loadbar::minimum_thickness(1400, 4096, edge, plain, text_scale, settings, 2),
            "The marks do not change the readable thickness");
    require(reference.cores.size() == layout.cores.size(), "The reference shows each processor");
    for (std::size_t i = 0; i < layout.cores.size(); ++i) {
        const auto &box = layout.cores[i].label;
        const auto &other = reference.cores[i].label;
        if (processors[layout.cores[i].processor].efficiency_class == 1U) {
            require(layout.cores[i].processor == reference.cores[i].processor && box.x == other.x &&
                        box.y == other.y && box.width == other.width && box.height == other.height,
                    "The marks do not move a P tile");
        }
    }
    return cells - count;
}
// The cases of the rule. `free` is the expected number of free cells when the first P row has
// all P-cores; a vertical bar can have fewer P columns, so it is checked only for the top bar.
struct Case {
    unsigned performance_cores, efficient, low_power;
    int free;
    const char *message;
};
void second_group_tests() {
    const std::array cases{
        // One row with free cells: 6 P-cores with two threads, 8 E-cores, 2 low-power E-cores.
        Case{6, 8, 2, 14, "One row of the second group with free cells"},
        // One full row: the low-power tiles follow the E tiles.
        Case{2, 6, 2, 0, "A row of the second group with no free cell"},
        // Two rows: the low-power tiles end the second row, the free cells come before them.
        Case{2, 7, 3, 6, "Two rows of the second group"},
        // More low-power tiles than one row: they end the last row and fill the row before it.
        Case{1, 1, 6, 1, "Low-power tiles in two rows"},
        // No E-core: the low-power tiles are at the end of the row.
        Case{2, 0, 2, 6, "Only low-power tiles in the second group"},
        // No mark: the E tiles take the first cells, as before.
        Case{2, 9, 0, 7, "A second group with no mark"},
    };
    for (const auto &item : cases) {
        const auto processors = hybrid(item.performance_cores, item.efficient, item.low_power);
        for (const bool squares : {false, true}) {
            for (const auto edge : kEdges) {
                for (const float text_scale : {1.0F, 1.5F}) {
                    const int free = check_second_group(processors, edge, squares, text_scale);
                    require(edge != Edge::top || free == item.free, item.message);
                }
            }
        }
    }
}
bool same_layout(const Layout &left, const Layout &right) {
    return left.fits == right.fits &&
           std::ranges::equal(left.cores, right.cores, [](const auto &a, const auto &b) {
               return a.processor == b.processor && a.label.x == b.label.x &&
                      a.label.y == b.label.y && a.label.width == b.label.width &&
                      a.label.height == b.label.height;
           });
}
// A grid with no hybrid classes ignores the mark: one class, or a processor with no class.
void uniform_tests() {
    auto one_class = hybrid(2, 6, 2);
    for (auto &processor : one_class) {
        processor.efficiency_class = 0;
    }
    auto no_class = hybrid(2, 6, 2);
    no_class.front().efficiency_class.reset();
    for (const auto *processors : {&one_class, &no_class}) {
        for (const bool squares : {false, true}) {
            for (const auto edge : kEdges) {
                require(same_layout(layout_of(*processors, edge, squares, 1),
                                    layout_of(unmarked(*processors), edge, squares, 1)),
                        "The mark changes nothing in a uniform grid");
            }
        }
    }
}
} // namespace

void run_low_power_layout_tests() {
    second_group_tests();
    uniform_tests();
}
