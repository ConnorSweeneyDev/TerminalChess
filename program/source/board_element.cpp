#include "board_element.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include <ftxui/dom/elements.hpp>
#include <ftxui/dom/node.hpp>
#include <ftxui/dom/requirement.hpp>
#include <ftxui/screen/box.hpp>
#include <ftxui/screen/color.hpp>
#include <ftxui/screen/screen.hpp>

namespace
{
  struct rgb
  {
    float red{};
    float green{};
    float blue{};
  };
  rgb operator*(const rgb &color, const float factor)
  { return {color.red * factor, color.green * factor, color.blue * factor}; }
  ftxui::Color to_color(const rgb &color)
  {
    // Brightened colours can exceed the maximum.
    const auto convert{[](const float value)
                       { return static_cast<std::uint8_t>(std::lround(std::clamp(value, 0.0F, 255.0F))); }};
    return ftxui::Color::RGB(convert(color.red), convert(color.green), convert(color.blue));
  }

  constexpr rgb light_square{146, 146, 146};
  constexpr rgb dark_square{90, 90, 90};
  constexpr rgb light_highlight{120, 146, 168};
  constexpr rgb dark_highlight{68, 94, 116};

  // The colour of the squares of the last move.
  rgb highlight(const review::judgement judgement, const bool is_light)
  {
    switch (judgement)
    {
      case review::judgement::inaccuracy: return is_light ? rgb{181, 174, 81} : rgb{130, 123, 44};
      case review::judgement::mistake: return is_light ? rgb{180, 128, 88} : rgb{129, 82, 50};
      case review::judgement::blunder: return is_light ? rgb{172, 98, 103} : rgb{120, 58, 64};
      default: return is_light ? light_highlight : dark_highlight;
    }
  }
  constexpr rgb white_fill{250, 240, 220};
  constexpr rgb black_fill{28, 28, 28};

  struct point
  {
    float x{};
    float y{};
  };
  struct ellipse
  {
    point center{};
    float radius_x{};
    float radius_y{};
  };
  // Every shape is drawn on a square that is 45 units wide, with the origin at its top left. They fit between 5 and 40
  // across and 6 and 40 down, are centred, stand on the same base apart from the pawn, and leave the top right corner free
  // for the name of the square.
  struct shape
  {
    std::vector<std::vector<point>> polygons{};
    std::vector<ellipse> ellipses{};
    // Cut out of the shape.
    std::vector<std::vector<point>> gaps{};
    // Only drawn on squares that are large enough for them.
    std::vector<std::vector<point>> lines{};
  };

  std::vector<point> rectangle(const float left, const float top, const float right, const float bottom)
  { return {{left, top}, {right, top}, {right, bottom}, {left, bottom}}; }

  const shape &shape_of(const char piece)
  {
    static const std::map<char, shape> shapes{
      {'p',
       {{rectangle(15.5F, 21, 29.5F, 24.5F), {{19, 24}, {26, 24}, {29, 33}, {16, 33}},
         rectangle(14.5F, 32, 30.5F, 36), rectangle(11.5F, 35.5F, 33.5F, 40)},
        {{{22.5F, 15.5F}, 6, 6}},
        {},
        {}}},
      {'r',
       {{rectangle(10, 6, 35, 15), {{11, 14.5F}, {34, 14.5F}, {30, 19}, {15, 19}}, rectangle(15, 18, 30, 33),
         rectangle(12, 32, 33, 36), rectangle(8.5F, 35.5F, 36.5F, 40)},
        {},
        {rectangle(15.5F, 5, 19, 10), rectangle(26, 5, 29.5F, 10)},
        {}}},
      {'n',
       {{{{14.5F, 33}, {15, 29.5F}, {18, 26},    {21.5F, 23},   {22, 20.5F}, {18.5F, 22.5F}, {15, 23.5F},
          {13, 26.5F}, {10, 27.5F}, {7, 25},     {7.5F, 21.5F}, {12, 14.5F}, {13.5F, 11.5F}, {13, 6},
          {15.5F, 6},  {17.8F, 9},  {19, 6},      {21.5F, 6},    {23, 9.3F},     {28, 11.5F},   {32.5F, 17}, {34.5F, 24},    {34, 33}},
         rectangle(12, 32, 34, 36), rectangle(8.5F, 35.5F, 36.5F, 40)},
        {},
        {},
        {rectangle(15.5F, 13.8F, 17.7F, 15.8F)}}},
      {'b',
       {{{{22.5F, 9}, {27.5F, 13.5F}, {31.5F, 19}, {32, 24}, {28, 29.5F}, {17, 29.5F}, {13, 24}, {13.5F, 19}, {17.5F, 13.5F}},
         rectangle(15.5F, 29, 29.5F, 32.5F), rectangle(12, 32, 33, 36), rectangle(8.5F, 35.5F, 36.5F, 40)},
        {{{22.5F, 8.8F}, 2.8F, 2.8F}},
        {{{27.2F, 13}, {29.2F, 15.4F}, {25.4F, 21.5F}, {23.4F, 20.3F}}},
        {}}},
      {'q',
       {{{{7.5F, 15}, {13.5F, 23}, {14.8F, 11}, {19.3F, 21}, {22.5F, 9}, {25.7F, 21}, {30.2F, 11}, {31.5F, 23},
          {37.5F, 15}, {33.5F, 32.5F}, {11.5F, 32.5F}},
         rectangle(12, 32, 33, 36), rectangle(8.5F, 35.5F, 36.5F, 40)},
        {{{7.7F, 15}, 2.2F, 2.2F},
         {{14.8F, 11}, 2.2F, 2.2F},
         {{22.5F, 8.4F}, 2.4F, 2.4F},
         {{30.2F, 11}, 2.2F, 2.2F},
         {{37.3F, 15}, 2.2F, 2.2F}},
        {},
        {}}},
      {'k',
       {{rectangle(20.6F, 6, 24.4F, 22), rectangle(17, 9, 28, 12.6F),
         {{7, 25}, {22.5F, 18}, {38, 25}, {33, 32.5F}, {12, 32.5F}}, rectangle(12, 32, 33, 36),
         rectangle(8.5F, 35.5F, 36.5F, 40)},
        {{{14.2F, 22}, 8.2F, 6.3F}, {{30.8F, 22}, 8.2F, 6.3F}},
        {},
        {{{10.5F, 22.5F}, {13.5F, 19.5F}, {17.5F, 20.5F}, {19.8F, 26.5F}, {13, 26.5F}},
         {{34.5F, 22.5F}, {31.5F, 19.5F}, {27.5F, 20.5F}, {25.2F, 26.5F}, {32, 26.5F}}}}},
    };
    return shapes.at(piece);
  }

  constexpr int smallest_lined_square{7};
  constexpr float shape_bottom{40};

  bool contains(const std::vector<point> &polygon, const point &position)
  {
    bool is_inside{};
    for (std::size_t index{}, previous{polygon.size() - 1}; index < polygon.size(); previous = index++)
    {
      const auto &a{polygon[index]};
      const auto &b{polygon[previous]};
      if ((a.y > position.y) != (b.y > position.y) &&
          position.x < (b.x - a.x) * (position.y - a.y) / (b.y - a.y) + a.x)
        is_inside = !is_inside;
    }
    return is_inside;
  }
  bool contains(const ellipse &ellipse, const point &position)
  {
    const auto x{(position.x - ellipse.center.x) / ellipse.radius_x};
    const auto y{(position.y - ellipse.center.y) / ellipse.radius_y};
    return x * x + y * y <= 1.0F;
  }
  template <typename type> bool any_contains(const std::vector<type> &parts, const point &position)
  {
    for (const auto &part : parts)
      if (contains(part, position)) return true;
    return false;
  }
  bool is_inside(const shape &shape, const point &position)
  {
    return (any_contains(shape.polygons, position) || any_contains(shape.ellipses, position)) &&
           !any_contains(shape.gaps, position);
  }

  // Shapes do not survive squares that only have a few quadrants, so for the smaller ones every quadrant is placed by hand.
  using sprite = std::vector<std::string>;
  const std::map<char, sprite> *sprites_of(const int rows)
  {
    static const std::map<int, std::map<char, sprite>> sprites{
      {3,
       {
         {'p',
          {"............",
           "............",
           "....####....",
           ".....##.....",
           "....####....",
           "...######..."}},
         {'r',
          {"............",
           "..##.##.##..",
           "..########..",
           "...######...",
           "...######...",
           "..########.."}},
         {'n',
          {"............",
           "....###.....",
           "..########..",
           ".###..####..",
           ".....#####..",
           "..########.."}},
         {'b',
          {"............",
           ".....##.....",
           "....#.##....",
           "...######...",
           "....####....",
           "..########.."}},
         {'q',
          {"............",
           ".....##.....",
           ".#.#.##.#.#.",
           ".##########.",
           "..########..",
           "..########.."}},
         {'k',
          {"............",
           ".....##.....",
           "....####....",
           ".###.##.###.",
           ".##########.",
           "..########.."}},
       }},
      {4,
       {
         {'p',
          {"................",
           "................",
           "......####......",
           "......####......",
           ".......##.......",
           ".....######.....",
           "....########....",
           "................"}},
         {'r',
          {"................",
           "....##.##.##....",
           "....########....",
           ".....######.....",
           ".....######.....",
           "....########....",
           "...##########...",
           "................"}},
         {'n',
          {"................",
           ".....##.##......",
           "....########....",
           "..###########...",
           "..###..######...",
           "......######....",
           "...##########...",
           "................"}},
         {'b',
          {"................",
           ".......##.......",
           "......#.##......",
           ".....##.###.....",
           ".....######.....",
           "......####......",
           "...##########...",
           "................"}},
         {'q',
          {"................",
           ".......##.......",
           "..#..#.##.#..#..",
           "..##.######.##..",
           "...##########...",
           "....########....",
           "...##########...",
           "................"}},
         {'k',
          {"................",
           ".......##.......",
           ".....######.....",
           "..###..##..###..",
           "..############..",
           "...##########...",
           "...##########...",
           "................"}},
       }},
      {5,
       {
         {'p',
          {"....................",
           "....................",
           "........####........",
           ".......######.......",
           "........####........",
           ".......######.......",
           "........####........",
           ".......######.......",
           ".....##########.....",
           "...................."}},
         {'r',
          {"....................",
           "....###..##..###....",
           "....############....",
           ".....##########.....",
           "......########......",
           "......########......",
           "......########......",
           ".....##########.....",
           "...##############...",
           "...................."}},
         {'n',
          {"....................",
           ".......#..##........",
           "......#########.....",
           "....##.#########....",
           "..##############....",
           "..####...#######....",
           ".......########.....",
           ".....##########.....",
           "...##############...",
           "...................."}},
         {'b',
          {"....................",
           ".........##.........",
           "........####........",
           ".......###..#.......",
           "......###..###......",
           "......########......",
           ".......######.......",
           "......########......",
           "...##############...",
           "...................."}},
         {'q',
          {"....................",
           ".........##.........",
           "..#...#..##..#...#..",
           "..##..##.##.##..##..",
           "...##.########.##...",
           "...##############...",
           "....############....",
           ".....##########.....",
           "...##############...",
           "...................."}},
         {'k',
          {"....................",
           ".........##.........",
           ".......######.......",
           ".........##.........",
           "...#####.##.#####...",
           "..######.##.######..",
           "...##############...",
           ".....##########.....",
           "...##############...",
           "...................."}},
       }},
      {6,
       {
         {'p',
          {"........................",
           "........................",
           "..........####..........",
           ".........######.........",
           ".........######.........",
           "..........####..........",
           "........########........",
           "..........####..........",
           ".........######.........",
           "........########........",
           "......############......",
           "........................"}},
         {'r',
          {"........................",
           ".....###..####..###.....",
           ".....##############.....",
           ".....##############.....",
           ".......##########.......",
           "........########........",
           "........########........",
           "........########........",
           "........########........",
           "......############......",
           "....################....",
           "........................"}},
         {'n',
          {"........................",
           ".......##..##...........",
           ".......##########.......",
           "......##.##########.....",
           "....###############.....",
           "...#######.#########....",
           "...#####..##########....",
           ".........##########.....",
           ".......############.....",
           "......#############.....",
           "....################....",
           "........................"}},
         {'b',
          {"........................",
           "...........##...........",
           "..........####..........",
           ".........####.#.........",
           "........####..##........",
           ".......####..####.......",
           ".......##########.......",
           "........########........",
           ".........######.........",
           ".......##########.......",
           "....################....",
           "........................"}},
         {'q',
          {"........................",
           "...........##...........",
           "...........##...........",
           "..##...##..##..##...##..",
           "...##..##..##..##..##...",
           "...###.##########.###...",
           "...##################...",
           "....################....",
           ".....##############.....",
           "......############......",
           "....################....",
           "........................"}},
         {'k',
          {"........................",
           "...........##...........",
           ".........######.........",
           "...........##...........",
           "....#####..##..#####....",
           "..########.##.########..",
           "..####...######...####..",
           "...####..######..####...",
           "....################....",
           "......############......",
           "....################....",
           "........................"}},
       }},
    };
    const auto found{sprites.find(rows)};
    return found == sprites.end() ? nullptr : &found->second;
  }

  // A cell is examined as a grid of points, which is as fine as the characters that can fill it.
  constexpr int grid_columns{8};
  constexpr int grid_rows{16};
  using grid = std::array<bool, static_cast<std::size_t>(grid_columns *grid_rows)>;

  constexpr int eighth_penalty{12};

  struct character_shape
  {
    std::string character{};
    grid filled{};
    // Eighths leave small notches next to quadrants, so they have to be clearly better.
    int penalty{};
  };

  // Every character that divides a cell in two along straight edges. Those that fill the opposite part are missing, as
  // the colours can be swapped instead.
  const std::vector<character_shape> &character_shapes()
  {
    static const auto shapes{
      []
      {
        std::vector<character_shape> result{};
        const auto add{[&result](const std::string &character, const int penalty, const auto &is_filled)
                       {
                         character_shape next{character, {}, penalty};
                         for (int y{}; y < grid_rows; ++y)
                           for (int x{}; x < grid_columns; ++x)
                             next.filled.at(static_cast<std::size_t>(y * grid_columns + x)) = is_filled(x, y);
                         result.push_back(std::move(next));
                       }};
        add(" ", 0, [](int, int) { return false; });
        const std::array<std::string, 7> lower{"▁", "▂", "▃", "▄", "▅", "▆", "▇"};
        const std::array<std::string, 7> left{"▏", "▎", "▍", "▌", "▋", "▊", "▉"};
        for (int index{}; index < 7; ++index)
        {
          add(lower.at(static_cast<std::size_t>(index)), index == 3 ? 0 : eighth_penalty,
              [index](int, const int y) { return y >= grid_rows - (index + 1) * grid_rows / 8; });
          add(left.at(static_cast<std::size_t>(index)), index == 3 ? 0 : eighth_penalty,
              [index](const int x, int) { return x < (index + 1) * grid_columns / 8; });
        }
        const std::array<std::pair<std::string, int>, 5> quadrants{
          {{"▘", 0b0001}, {"▝", 0b0010}, {"▖", 0b0100}, {"▗", 0b1000}, {"▚", 0b1001}}};
        for (const auto &[character, mask] : quadrants)
          add(character, 0, [mask](const int x, const int y)
              { return ((mask >> ((x >= grid_columns / 2 ? 1 : 0) + (y >= grid_rows / 2 ? 2 : 0))) & 1) != 0; });
        return result;
      }()};
    return shapes;
  }

  struct cell
  {
    std::string character{" "};
    // Whether the character itself shows the square, with the piece behind it.
    bool is_swapped{};
    bool is_empty{true};
  };

  // Blending colours would allow for smoother edges, but only makes the pieces look blurry at this resolution. Every
  // cell is therefore filled with the character that is closest to the shape.
  std::vector<cell> rasterize(const char piece, const int columns, const int rows)
  {
    const auto &shape{shape_of(piece)};
    const auto *const sprites{sprites_of(rows)};
    const auto has_lines{rows >= smallest_lined_square};
    // Every piece stands at the same height, which is moved to the nearest half of a cell for a clean edge.
    const auto half_row{45.0F / static_cast<float>(rows * 2)};
    const auto stretch{shape_bottom / (std::round(shape_bottom / half_row) * half_row)};
    std::vector<cell> cells{};
    for (int row{}; row < rows; ++row)
      for (int column{}; column < columns; ++column)
      {
        grid wanted{};
        for (int y{}; y < grid_rows; ++y)
          for (int x{}; x < grid_columns; ++x)
          {
            if (sprites)
            {
              const auto &line{sprites->at(piece).at(static_cast<std::size_t>(row * 2 + y / (grid_rows / 2)))};
              wanted.at(static_cast<std::size_t>(y * grid_columns + x)) =
                line.at(static_cast<std::size_t>(column * 2 + x / (grid_columns / 2))) == '#';
              continue;
            }
            const point position{
              (static_cast<float>(column * grid_columns + x) + 0.5F) * 45.0F / static_cast<float>(columns * grid_columns),
              (static_cast<float>(row * grid_rows + y) + 0.5F) * 45.0F * stretch / static_cast<float>(rows * grid_rows)};
            wanted.at(static_cast<std::size_t>(y * grid_columns + x)) =
              is_inside(shape, position) && !(has_lines && any_contains(shape.lines, position));
          }

        cell best{};
        auto fewest_errors{std::numeric_limits<int>::max()};
        for (const auto &candidate : character_shapes())
        {
          int errors{};
          for (std::size_t index{}; index < wanted.size(); ++index)
            if (wanted.at(index) != candidate.filled.at(index)) ++errors;
          const auto swapped_errors{grid_columns * grid_rows - errors};
          const auto total{std::min(errors, swapped_errors) + candidate.penalty};
          if (total >= fewest_errors) continue;
          fewest_errors = total;
          const auto is_swapped{swapped_errors < errors};
          best = {candidate.character, is_swapped, candidate.character == " " && !is_swapped};
        }
        cells.push_back(best);
      }
    return cells;
  }

  const std::vector<cell> &draw_piece(const char piece, const int columns, const int rows)
  {
    // Only one size is on screen at a time, so older ones are discarded.
    static int cached_rows{};
    static std::map<char, std::vector<cell>> drawings{};
    if (cached_rows != rows) drawings.clear();
    cached_rows = rows;
    const auto type{static_cast<char>(std::tolower(static_cast<unsigned char>(piece)))};
    auto found{drawings.find(type)};
    if (found == drawings.end()) found = drawings.emplace(type, rasterize(type, columns, rows)).first;
    return found->second;
  }

  class board_node : public ftxui::Node
  {
  public:
    explicit board_node(const board_options &board) : options{board}
    {
      square_columns = options.square_rows == 1 ? 3 : options.square_rows * 2;
      // Larger squares have room for their own name, as opposed to labels around the board.
      has_margin = options.square_rows < 4;
    }

    void ComputeRequirement() override
    {
      requirement_.min_x = square_columns * 8 + (has_margin ? 2 : 0);
      requirement_.min_y = options.square_rows * 8 + (has_margin ? 1 : 0);
    }

    void Render(ftxui::Screen &screen) override
    {
      const auto left{box_.x_min + (has_margin ? 2 : 0)};
      for (int row{}; row < 8; ++row)
        for (int column{}; column < 8; ++column)
          draw_square(screen, left + column * square_columns, box_.y_min + row * options.square_rows,
                      options.is_flipped ? 7 - column : column, options.is_flipped ? row : 7 - row);
      if (!has_margin) return;
      for (int index{}; index < 8; ++index)
      {
        const auto rank{options.is_flipped ? index : 7 - index};
        const auto file{options.is_flipped ? 7 - index : index};
        put_label(screen, box_.x_min, box_.y_min + index * options.square_rows + options.square_rows / 2,
                  static_cast<char>('1' + rank));
        put_label(screen, left + index * square_columns + (square_columns - 1) / 2,
                  box_.y_min + options.square_rows * 8, static_cast<char>('a' + file));
      }
    }

  private:
    static bool is_visible(const ftxui::Screen &screen, const int x, const int y)
    { return screen.stencil.Contain(x, y); }

    static void put_label(ftxui::Screen &screen, const int x, const int y, const char character)
    {
      if (!is_visible(screen, x, y)) return;
      auto &cell{screen.CellAt(x, y)};
      cell.character = std::string(1, character);
      cell.dim = true;
    }

    void draw_square(ftxui::Screen &screen, const int left, const int top, const int file, const int rank) const
    {
      const auto index{rank * 8 + file};
      const auto piece{options.pieces.at(static_cast<std::size_t>(index))};
      const auto is_light{(rank + file) % 2 == 1};
      const auto is_highlighted{index == options.from || index == options.to};
      const auto &square{is_highlighted ? highlight(options.judgement, is_light)
                                        : (is_light ? light_square : dark_square)};
      const auto background{to_color(square)};
      const auto use_letters{options.square_rows < smallest_drawn_square};
      const auto *drawing{
        piece == ' ' || use_letters
          ? nullptr
          : &draw_piece(piece, square_columns, options.square_rows)};
      const auto fill{to_color(piece >= 'a' ? black_fill : white_fill)};

      for (int row{}; row < options.square_rows; ++row)
        for (int column{}; column < square_columns; ++column)
        {
          if (!is_visible(screen, left + column, top + row)) continue;
          auto &target{screen.CellAt(left + column, top + row)};
          target.character = " ";
          target.background_color = background;
          if (drawing)
          {
            const auto &source{drawing->at(static_cast<std::size_t>(row * square_columns + column))};
            target.character = source.character;
            target.foreground_color = source.is_swapped ? background : fill;
            target.background_color = source.is_swapped ? fill : background;
          }
          else if (piece != ' ' && row == options.square_rows / 2 && column == (square_columns - 1) / 2)
          {
            target.character = std::string(1, piece);
            target.foreground_color = fill;
            target.bold = true;
          }
        }

      if (has_margin) return;
      if (drawing && !(drawing->at(static_cast<std::size_t>(square_columns - 2)).is_empty &&
                       drawing->at(static_cast<std::size_t>(square_columns - 1)).is_empty))
        return;
      const std::string name{static_cast<char>('A' + file), static_cast<char>('1' + rank)};
      for (int offset{}; offset < 2; ++offset)
      {
        const auto x{left + square_columns - 2 + offset};
        if (!is_visible(screen, x, top)) continue;
        auto &target{screen.CellAt(x, top)};
        target.character = std::string(1, name.at(static_cast<std::size_t>(offset)));
        target.foreground_color = to_color(square * (is_light ? 0.72F : 1.5F));
        target.background_color = background;
      }
    }

    board_options options{};
    int square_columns{};
    bool has_margin{};
  };
}

ftxui::Element board_element(const board_options &options) { return std::make_shared<board_node>(options); }
