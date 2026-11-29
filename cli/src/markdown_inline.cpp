// CommonMark + GFM inline reader for `pmdocs facts` (see markdown_inline.hpp).
// It follows the CommonMark 0.31 inline algorithm (delimiter runs, the
// "look for link or image" procedure) as micromark implements it, without
// building HTML.

#include "pmdocs/markdown_inline.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <iterator>
#include <list>
#include <optional>
#include <utility>

namespace pmdocs::markdown {
namespace {

struct CodePointRange {
  char32_t first;
  char32_t last;
};

constexpr CodePointRange kPunctuationRanges[] = {
#include "markdown_punctuation_table.inc"
};

struct NamedEntity {
  const char* name;
  const char* value;
};

constexpr NamedEntity kNamedEntities[] = {
#include "html_entities_table.inc"
};

constexpr std::string_view kNoBreakSpace = "\xc2\xa0";

bool is_ascii_alpha(char ch) {
  return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z');
}

bool is_ascii_digit(char ch) {
  return ch >= '0' && ch <= '9';
}

bool is_ascii_alnum(char ch) {
  return is_ascii_alpha(ch) || is_ascii_digit(ch);
}

bool is_hex_digit(char ch) {
  return is_ascii_digit(ch) || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F');
}

bool is_space_or_tab(char ch) {
  return ch == ' ' || ch == '\t';
}

char ascii_lower(char ch) {
  return ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch - 'A' + 'a') : ch;
}

using NodeList = std::list<InlineNode>;
using NodeIt = NodeList::iterator;

InlineNode make_node(InlineNode::Kind kind, std::string value, std::size_t begin, std::size_t end) {
  InlineNode node;
  node.kind = kind;
  node.value = std::move(value);
  node.begin = begin;
  node.end = end;
  return node;
}

// mdast-util-to-string (image alt): text, code and HTML values, image alts.
void to_string(const InlineNode& node, std::string& out) {
  switch (node.kind) {
    case InlineNode::Kind::Text:
    case InlineNode::Kind::Code:
    case InlineNode::Kind::Html:
      out += node.value;
      return;
    case InlineNode::Kind::Image:
      out += node.value;
      return;
    default:
      for (const auto& child : node.children) {
        to_string(child, out);
      }
  }
}

class InlineParser {
public:
  InlineParser(std::string_view source, const InlineOptions& options) : source_{source}, options_{options} {}

  std::vector<InlineNode> run() {
    while (pos_ < source_.size()) {
      const char ch = source_[pos_];

      switch (ch) {
        case '\n':
          line_ending();
          break;
        case '\\':
          backslash();
          break;
        case '`':
          code_span();
          break;
        case '*':
        case '_':
        case '~':
          delimiter_run(ch);
          break;
        case '[':
          open_bracket(false);
          break;
        case '!':
          if (pos_ + 1 < source_.size() && source_[pos_ + 1] == '[') {
            open_bracket(true);
          } else {
            text(pos_, pos_ + 1, "!");
            ++pos_;
          }
          break;
        case ']':
          close_bracket();
          break;
        case '<':
          angle();
          break;
        case '&':
          entity();
          break;
        default:
          plain_run();
      }
    }

    trim_final_whitespace();
    process_emphasis(0);

    std::vector<InlineNode> result{std::make_move_iterator(nodes_.begin()), std::make_move_iterator(nodes_.end())};
    merge_text_nodes(result);
    return result;
  }

private:
  struct Delimiter {
    NodeIt node;
    char ch = '*';
    std::size_t count = 0;
    std::size_t original = 0;
    bool can_open = false;
    bool can_close = false;
  };

  struct Bracket {
    NodeIt node;
    bool image = false;
    bool active = true;
    std::size_t delimiter_bottom = 0;
    // Offset just after the `[`.
    std::size_t text_begin = 0;
  };

  std::string_view source_;
  InlineOptions options_;
  std::size_t pos_ = 0;
  NodeList nodes_;
  std::vector<Delimiter> delimiters_;
  std::vector<Bracket> brackets_;

  NodeIt text(std::size_t begin, std::size_t end, std::string value) {
    nodes_.push_back(make_node(InlineNode::Kind::Text, std::move(value), begin, end));
    return std::prev(nodes_.end());
  }

  bool is_special(char ch) const {
    switch (ch) {
      case '\n':
      case '\\':
      case '`':
      case '*':
      case '_':
      case '~':
      case '[':
      case '!':
      case ']':
      case '<':
      case '&':
        return true;
      default:
        return false;
    }
  }

  void plain_run() {
    const auto begin = pos_;

    while (pos_ < source_.size() && !is_special(source_[pos_])) {
      ++pos_;
    }

    text(begin, pos_, std::string{source_.substr(begin, pos_ - begin)});
  }

  // Spaces and tabs before a line ending: two or more spaces make a hard break.
  void line_ending() {
    bool hard = false;

    if (!nodes_.empty() && nodes_.back().kind == InlineNode::Kind::Text) {
      auto& last = nodes_.back();
      std::size_t spaces = 0;

      while (spaces < last.value.size() && last.value[last.value.size() - 1 - spaces] == ' ') {
        ++spaces;
      }

      hard = spaces >= 2;

      while (!last.value.empty() && is_space_or_tab(last.value.back())) {
        last.value.pop_back();
        --last.end;
      }
    }

    const auto begin = pos_;
    ++pos_;

    if (hard) {
      nodes_.push_back(make_node(InlineNode::Kind::Break, "", begin, pos_));
    } else {
      text(begin, pos_, "\n");
    }

    while (pos_ < source_.size() && is_space_or_tab(source_[pos_])) {
      ++pos_;
    }
  }

  void backslash() {
    const auto begin = pos_;

    if (pos_ + 1 < source_.size()) {
      const char next = source_[pos_ + 1];

      if (next == '\n') {
        nodes_.push_back(make_node(InlineNode::Kind::Break, "", begin, pos_ + 2));
        pos_ += 2;

        while (pos_ < source_.size() && is_space_or_tab(source_[pos_])) {
          ++pos_;
        }

        return;
      }

      if (is_ascii_punctuation(static_cast<unsigned char>(next))) {
        text(begin, pos_ + 2, std::string(1, next));
        pos_ += 2;
        return;
      }
    }

    text(begin, pos_ + 1, "\\");
    ++pos_;
  }

  std::size_t run_length(std::size_t at, char ch) const {
    std::size_t length = 0;

    while (at + length < source_.size() && source_[at + length] == ch) {
      ++length;
    }

    return length;
  }

  void code_span() {
    const auto begin = pos_;
    const auto length = run_length(pos_, '`');
    auto search = begin + length;

    while (search < source_.size()) {
      const auto next = source_.find('`', search);

      if (next == std::string_view::npos) {
        break;
      }

      const auto closing = run_length(next, '`');

      if (closing == length) {
        std::string value{source_.substr(begin + length, next - begin - length)};
        std::ranges::replace(value, '\n', ' ');

        const bool all_spaces = std::ranges::all_of(value, [](char ch) { return ch == ' '; });

        if (!all_spaces && value.size() >= 2 && value.front() == ' ' && value.back() == ' ') {
          value = value.substr(1, value.size() - 2);
        }

        if (options_.table_cell) {
          std::string unescaped;

          for (std::size_t index = 0; index < value.size(); ++index) {
            if (value[index] == '\\' && index + 1 < value.size() && value[index + 1] == '|') {
              continue;
            }

            unescaped += value[index];
          }

          value = std::move(unescaped);
        }

        nodes_.push_back(make_node(InlineNode::Kind::Code, std::move(value), begin, next + closing));
        pos_ = next + closing;
        return;
      }

      search = next + closing;
    }

    text(begin, begin + length, std::string(length, '`'));
    pos_ = begin + length;
  }

  // Flanking (micromark classifyCharacter: whitespace, punctuation, other).
  enum class CharClass { Whitespace, Punctuation, Other };

  static CharClass classify(char32_t code_point) {
    if (code_point == 0 || is_unicode_whitespace(code_point)) {
      return CharClass::Whitespace;
    }

    if (is_unicode_punctuation(code_point)) {
      return CharClass::Punctuation;
    }

    return CharClass::Other;
  }

  void delimiter_run(char ch) {
    const auto begin = pos_;
    const auto length = run_length(pos_, ch);
    pos_ += length;

    if (ch == '~' && length > 2) {
      text(begin, pos_, std::string(length, ch));
      return;
    }

    const auto before = classify(begin == 0 ? 0 : decode_utf8_before(source_, begin));
    std::size_t after_length = 0;
    const auto after = classify(pos_ >= source_.size() ? 0 : decode_utf8_at(source_, pos_, after_length));

    const bool left = after != CharClass::Whitespace
      && (after != CharClass::Punctuation || before != CharClass::Other);
    const bool right = before != CharClass::Whitespace
      && (before != CharClass::Punctuation || after != CharClass::Other);

    bool can_open = left;
    bool can_close = right;

    if (ch == '_') {
      can_open = left && (!right || before == CharClass::Punctuation);
      can_close = right && (!left || after == CharClass::Punctuation);
    }

    const auto node = text(begin, pos_, std::string(length, ch));

    if (can_open || can_close) {
      delimiters_.push_back({node, ch, length, length, can_open, can_close});
    }
  }

  void open_bracket(bool image) {
    const auto begin = pos_;
    pos_ += image ? 2 : 1;
    const auto node = text(begin, pos_, image ? "![" : "[");
    brackets_.push_back({node, image, true, delimiters_.size(), pos_});
  }

  void skip_link_whitespace(std::size_t& at) const {
    bool newline = false;

    while (at < source_.size()) {
      if (is_space_or_tab(source_[at])) {
        ++at;
      } else if (source_[at] == '\n' && !newline) {
        newline = true;
        ++at;
      } else {
        break;
      }
    }
  }

  // `(destination "title")` after `]`; returns the offset after `)`.
  std::optional<std::size_t> inline_link_tail(std::size_t at) const {
    if (at >= source_.size() || source_[at] != '(') {
      return std::nullopt;
    }

    ++at;
    skip_link_whitespace(at);

    if (at < source_.size() && source_[at] == ')') {
      return at + 1;
    }

    // Destination.
    if (at < source_.size() && source_[at] == '<') {
      ++at;

      while (true) {
        if (at >= source_.size() || source_[at] == '\n' || source_[at] == '<') {
          return std::nullopt;
        }

        if (source_[at] == '\\' && at + 1 < source_.size() && is_ascii_punctuation(static_cast<unsigned char>(source_[at + 1]))) {
          at += 2;
          continue;
        }

        if (source_[at] == '>') {
          ++at;
          break;
        }

        ++at;
      }
    } else {
      const auto start = at;
      int depth = 0;

      while (at < source_.size()) {
        const auto ch = static_cast<unsigned char>(source_[at]);

        if (ch <= 0x20 || ch == 0x7f) {
          break;
        }

        if (ch == '\\' && at + 1 < source_.size() && is_ascii_punctuation(static_cast<unsigned char>(source_[at + 1]))) {
          at += 2;
          continue;
        }

        if (ch == '(') {
          if (++depth > 32) {
            return std::nullopt;
          }
        } else if (ch == ')') {
          if (depth == 0) {
            break;
          }

          --depth;
        }

        ++at;
      }

      if (at == start || depth != 0) {
        return std::nullopt;
      }
    }

    const auto before_whitespace = at;
    skip_link_whitespace(at);

    if (at < source_.size() && at != before_whitespace
        && (source_[at] == '"' || source_[at] == '\'' || source_[at] == '(')) {
      const char close = source_[at] == '(' ? ')' : source_[at];
      const char open = source_[at];
      ++at;

      while (true) {
        if (at >= source_.size()) {
          return std::nullopt;
        }

        if (source_[at] == '\\' && at + 1 < source_.size() && is_ascii_punctuation(static_cast<unsigned char>(source_[at + 1]))) {
          at += 2;
          continue;
        }

        if (source_[at] == close) {
          ++at;
          break;
        }

        if (open == '(' && source_[at] == '(') {
          return std::nullopt;
        }

        if (source_[at] == '\n') {
          // A blank line ends the title.
          auto probe = at + 1;

          while (probe < source_.size() && is_space_or_tab(source_[probe])) {
            ++probe;
          }

          if (probe >= source_.size() || source_[probe] == '\n') {
            return std::nullopt;
          }
        }

        ++at;
      }

      skip_link_whitespace(at);
    }

    if (at < source_.size() && source_[at] == ')') {
      return at + 1;
    }

    return std::nullopt;
  }

  // `[label]` at `at`: the label and the offset after `]`.
  std::optional<std::pair<std::string, std::size_t>> link_label(std::size_t at) const {
    if (at >= source_.size() || source_[at] != '[') {
      return std::nullopt;
    }

    const auto start = ++at;

    while (at < source_.size()) {
      if (source_[at] == '\\' && at + 1 < source_.size()) {
        at += 2;
        continue;
      }

      if (source_[at] == '[') {
        return std::nullopt;
      }

      if (source_[at] == ']') {
        if (at - start > 999) {
          return std::nullopt;
        }

        return std::make_pair(std::string{source_.substr(start, at - start)}, at + 1);
      }

      ++at;
    }

    return std::nullopt;
  }

  bool is_defined_link(std::string_view label) const {
    if (options_.definitions == nullptr) {
      return false;
    }

    const auto normalized = normalize_reference_label(label);
    return !normalized.empty() && options_.definitions->links.contains(normalized);
  }

  void close_bracket() {
    const auto begin = pos_;

    if (brackets_.empty()) {
      text(begin, begin + 1, "]");
      ++pos_;
      return;
    }

    auto bracket = brackets_.back();

    if (!bracket.active) {
      brackets_.pop_back();
      text(begin, begin + 1, "]");
      ++pos_;
      return;
    }

    const auto raw_text = source_.substr(bracket.text_begin, begin - bracket.text_begin);
    std::optional<std::size_t> after;
    bool footnote = false;

    // GFM footnote call: `[^label]` with a defined label.
    if (!bracket.image && raw_text.size() > 1 && raw_text.front() == '^' && options_.definitions != nullptr) {
      const auto label = raw_text.substr(1);
      const bool plain = std::ranges::none_of(label, [](char ch) { return ch == ' ' || ch == '\t' || ch == '\n'; });

      if (plain && options_.definitions->footnotes.contains(normalize_reference_label(label))) {
        footnote = true;
        after = begin + 1;
      }
    }

    if (!footnote) {
      after = inline_link_tail(begin + 1);
    }

    if (!after && !footnote) {
      if (const auto label = link_label(begin + 1)) {
        if (!label->first.empty()) {
          if (is_defined_link(label->first)) {
            after = label->second;
          }
        } else if (is_defined_link(raw_text)) {
          after = label->second;
        }
      } else if (is_defined_link(raw_text)) {
        after = begin + 1;
      }
    }

    if (!after) {
      brackets_.pop_back();
      text(begin, begin + 1, "]");
      ++pos_;
      return;
    }

    process_emphasis(bracket.delimiter_bottom);

    InlineNode link;
    link.kind = footnote ? InlineNode::Kind::FootnoteReference
      : (bracket.image ? InlineNode::Kind::Image : InlineNode::Kind::Link);
    link.begin = bracket.node->begin;
    link.end = *after;

    if (!footnote) {
      for (auto it = std::next(bracket.node); it != nodes_.end(); ++it) {
        link.children.push_back(std::move(*it));
      }
    }

    nodes_.erase(std::next(bracket.node), nodes_.end());
    delimiters_.resize(std::min(delimiters_.size(), bracket.delimiter_bottom));

    if (link.kind == InlineNode::Kind::Image) {
      merge_text_nodes(link.children);

      for (const auto& child : link.children) {
        to_string(child, link.value);
      }
    }

    *bracket.node = std::move(link);
    brackets_.pop_back();

    if (!bracket.image) {
      for (auto& earlier : brackets_) {
        if (!earlier.image) {
          earlier.active = false;
        }
      }
    }

    pos_ = *after;
  }

  void angle() {
    const auto begin = pos_;

    if (const auto end = autolink_end(begin)) {
      InlineNode link = make_node(InlineNode::Kind::Link, "", begin, *end);
      link.children.push_back(make_node(
        InlineNode::Kind::Text,
        std::string{source_.substr(begin + 1, *end - begin - 2)},
        begin + 1,
        *end - 1
      ));
      nodes_.push_back(std::move(link));
      pos_ = *end;
      return;
    }

    if (const auto end = html_end(begin)) {
      nodes_.push_back(make_node(InlineNode::Kind::Html, std::string{source_.substr(begin, *end - begin)}, begin, *end));
      pos_ = *end;
      return;
    }

    text(begin, begin + 1, "<");
    ++pos_;
  }

  std::optional<std::size_t> autolink_end(std::size_t at) const {
    // URI autolink: <scheme:...>
    auto cursor = at + 1;

    if (cursor < source_.size() && is_ascii_alpha(source_[cursor])) {
      const auto scheme_start = cursor;

      while (cursor < source_.size()
             && (is_ascii_alnum(source_[cursor]) || source_[cursor] == '+' || source_[cursor] == '.' || source_[cursor] == '-')) {
        ++cursor;
      }

      const auto scheme_length = cursor - scheme_start;

      if (scheme_length >= 2 && scheme_length <= 32 && cursor < source_.size() && source_[cursor] == ':') {
        ++cursor;

        while (cursor < source_.size()) {
          const auto ch = static_cast<unsigned char>(source_[cursor]);

          if (ch == '>') {
            return cursor + 1;
          }

          if (ch <= 0x20 || ch == '<' || ch == 0x7f) {
            break;
          }

          ++cursor;
        }
      }
    }

    // Email autolink.
    cursor = at + 1;
    const auto local_start = cursor;
    const std::string_view local_chars = ".!#$%&'*+/=?^_`{|}~-";

    while (cursor < source_.size() && (is_ascii_alnum(source_[cursor]) || local_chars.find(source_[cursor]) != std::string_view::npos)) {
      ++cursor;
    }

    if (cursor == local_start || cursor >= source_.size() || source_[cursor] != '@') {
      return std::nullopt;
    }

    ++cursor;

    while (true) {
      const auto label_start = cursor;

      while (cursor < source_.size() && (is_ascii_alnum(source_[cursor]) || source_[cursor] == '-')) {
        ++cursor;
      }

      const auto label_length = cursor - label_start;

      if (label_length == 0 || label_length > 63 || source_[label_start] == '-' || source_[cursor - 1] == '-') {
        return std::nullopt;
      }

      if (cursor < source_.size() && source_[cursor] == '.') {
        ++cursor;
        continue;
      }

      if (cursor < source_.size() && source_[cursor] == '>') {
        return cursor + 1;
      }

      return std::nullopt;
    }
  }

  // Whitespace inside a tag: spaces, tabs and at most one line ending.
  bool skip_tag_whitespace(std::size_t& at) const {
    const auto start = at;
    bool newline = false;

    while (at < source_.size()) {
      if (is_space_or_tab(source_[at])) {
        ++at;
      } else if (source_[at] == '\n' && !newline) {
        newline = true;
        ++at;
      } else {
        break;
      }
    }

    return at != start;
  }

  std::optional<std::size_t> html_end(std::size_t at) const {
    auto cursor = at + 1;

    if (cursor >= source_.size()) {
      return std::nullopt;
    }

    const char first = source_[cursor];

    // Open tag.
    if (is_ascii_alpha(first)) {
      while (cursor < source_.size() && (is_ascii_alnum(source_[cursor]) || source_[cursor] == '-')) {
        ++cursor;
      }

      while (true) {
        const bool had_space = skip_tag_whitespace(cursor);

        if (cursor >= source_.size()) {
          return std::nullopt;
        }

        if (source_[cursor] == '>') {
          return cursor + 1;
        }

        if (source_[cursor] == '/' && cursor + 1 < source_.size() && source_[cursor + 1] == '>') {
          return cursor + 2;
        }

        const char ch = source_[cursor];

        if (!had_space || !(is_ascii_alpha(ch) || ch == '_' || ch == ':')) {
          return std::nullopt;
        }

        while (cursor < source_.size()
               && (is_ascii_alnum(source_[cursor]) || source_[cursor] == '_' || source_[cursor] == '.'
                   || source_[cursor] == ':' || source_[cursor] == '-')) {
          ++cursor;
        }

        auto probe = cursor;
        skip_tag_whitespace(probe);

        if (probe < source_.size() && source_[probe] == '=') {
          ++probe;
          skip_tag_whitespace(probe);

          if (probe >= source_.size()) {
            return std::nullopt;
          }

          if (source_[probe] == '"' || source_[probe] == '\'') {
            const auto close = source_.find(source_[probe], probe + 1);

            if (close == std::string_view::npos) {
              return std::nullopt;
            }

            cursor = close + 1;
          } else {
            const auto value_start = probe;
            const std::string_view forbidden = "\"'=<>`";

            while (probe < source_.size()) {
              const auto ch2 = static_cast<unsigned char>(source_[probe]);

              if (ch2 <= 0x20 || forbidden.find(source_[probe]) != std::string_view::npos) {
                break;
              }

              ++probe;
            }

            if (probe == value_start) {
              return std::nullopt;
            }

            cursor = probe;
          }
        }
      }
    }

    // Closing tag.
    if (first == '/') {
      ++cursor;

      if (cursor >= source_.size() || !is_ascii_alpha(source_[cursor])) {
        return std::nullopt;
      }

      while (cursor < source_.size() && (is_ascii_alnum(source_[cursor]) || source_[cursor] == '-')) {
        ++cursor;
      }

      skip_tag_whitespace(cursor);

      if (cursor < source_.size() && source_[cursor] == '>') {
        return cursor + 1;
      }

      return std::nullopt;
    }

    const auto rest = source_.substr(at);

    // Comment.
    if (rest.starts_with("<!--")) {
      if (rest.starts_with("<!-->")) {
        return at + 5;
      }

      if (rest.starts_with("<!--->")) {
        return at + 6;
      }

      const auto close = source_.find("-->", at + 4);
      return close == std::string_view::npos ? std::nullopt : std::optional<std::size_t>{close + 3};
    }

    // Processing instruction.
    if (rest.starts_with("<?")) {
      const auto close = source_.find("?>", at + 2);
      return close == std::string_view::npos ? std::nullopt : std::optional<std::size_t>{close + 2};
    }

    // CDATA.
    if (rest.starts_with("<![CDATA[")) {
      const auto close = source_.find("]]>", at + 9);
      return close == std::string_view::npos ? std::nullopt : std::optional<std::size_t>{close + 3};
    }

    // Declaration.
    if (rest.starts_with("<!") && rest.size() > 2 && is_ascii_alpha(rest[2])) {
      const auto close = source_.find('>', at + 2);
      return close == std::string_view::npos ? std::nullopt : std::optional<std::size_t>{close + 1};
    }

    return std::nullopt;
  }

  void entity() {
    const auto begin = pos_;
    const auto semicolon = source_.find(';', begin + 1);

    if (semicolon != std::string_view::npos && semicolon - begin <= 33) {
      std::string decoded;

      if (decode_character_reference(source_.substr(begin + 1, semicolon - begin - 1), decoded)) {
        text(begin, semicolon + 1, std::move(decoded));
        pos_ = semicolon + 1;
        return;
      }
    }

    text(begin, begin + 1, "&");
    ++pos_;
  }

  void trim_final_whitespace() {
    if (!nodes_.empty() && nodes_.back().kind == InlineNode::Kind::Text) {
      auto& last = nodes_.back();

      // A delimiter run is never whitespace; only trim plain text.
      while (!last.value.empty() && is_space_or_tab(last.value.back())) {
        last.value.pop_back();
        --last.end;
      }

      if (last.value.empty()) {
        // Keep delimiters valid: only drop a node no delimiter points at.
        const auto it = std::prev(nodes_.end());
        const bool referenced = std::ranges::any_of(delimiters_, [&](const Delimiter& delimiter) { return delimiter.node == it; })
          || std::ranges::any_of(brackets_, [&](const Bracket& bracket) { return bracket.node == it; });

        if (!referenced) {
          nodes_.pop_back();
        }
      }
    }
  }

  void process_emphasis(std::size_t bottom) {
    std::size_t current = bottom;

    while (current < delimiters_.size()) {
      auto& closer = delimiters_[current];

      if (!closer.can_close) {
        ++current;
        continue;
      }

      std::optional<std::size_t> opener_index;

      for (std::size_t index = current; index-- > bottom;) {
        const auto& opener = delimiters_[index];

        if (opener.ch != closer.ch || !opener.can_open) {
          continue;
        }

        if (closer.ch == '~') {
          if (opener.count != closer.count) {
            continue;
          }
        } else if ((opener.can_close || closer.can_open)
                   && (opener.original + closer.original) % 3 == 0
                   && !(opener.original % 3 == 0 && closer.original % 3 == 0)) {
          continue;
        }

        opener_index = index;
        break;
      }

      if (!opener_index) {
        if (!closer.can_open) {
          delimiters_.erase(delimiters_.begin() + static_cast<std::ptrdiff_t>(current));
        } else {
          ++current;
        }

        continue;
      }

      auto& opener = delimiters_[*opener_index];
      const std::size_t use = closer.ch == '~' ? closer.count : (closer.count >= 2 && opener.count >= 2 ? 2 : 1);
      const auto kind = closer.ch == '~' ? InlineNode::Kind::Delete
        : (use == 2 ? InlineNode::Kind::Strong : InlineNode::Kind::Emphasis);

      opener.count -= use;
      closer.count -= use;
      opener.node->value.resize(opener.count);
      opener.node->end -= use;
      closer.node->value.erase(0, use);
      closer.node->begin += use;

      InlineNode wrapper;
      wrapper.kind = kind;
      wrapper.begin = opener.node->end;
      wrapper.end = closer.node->begin;

      for (auto it = std::next(opener.node); it != closer.node; ++it) {
        wrapper.children.push_back(std::move(*it));
      }

      nodes_.erase(std::next(opener.node), closer.node);
      nodes_.insert(closer.node, std::move(wrapper));

      // Delimiters between the two are gone (their nodes moved into the wrapper).
      delimiters_.erase(delimiters_.begin() + static_cast<std::ptrdiff_t>(*opener_index) + 1,
                        delimiters_.begin() + static_cast<std::ptrdiff_t>(current));
      current = *opener_index + 1;

      if (delimiters_[*opener_index].count == 0) {
        nodes_.erase(delimiters_[*opener_index].node);
        delimiters_.erase(delimiters_.begin() + static_cast<std::ptrdiff_t>(*opener_index));
        current = *opener_index;
      }

      if (delimiters_[current].count == 0) {
        nodes_.erase(delimiters_[current].node);
        delimiters_.erase(delimiters_.begin() + static_cast<std::ptrdiff_t>(current));
      }
    }

    delimiters_.resize(std::min(delimiters_.size(), bottom));
  }
};

// Which text a node contributes in each extraction mode.
enum class TextMode {
  // text.ts plainText: breaks are spaces, HTML is dropped.
  Comparable,
  // text.ts plainText with keepPlaceholders: `<remote>` kept.
  NameCell,
  // inlineText.ts toPlainText: breaks and HTML are dropped.
  Label,
};

bool is_placeholder_html(std::string_view value) {
  // /^<[A-Z][A-Z0-9]*(?:-[A-Z0-9]+)*>$/i
  if (value.size() < 3 || value.front() != '<' || value.back() != '>' || !is_ascii_alpha(value[1])) {
    return false;
  }

  bool after_dash = false;

  for (std::size_t index = 2; index + 1 < value.size(); ++index) {
    const char ch = value[index];

    if (is_ascii_alnum(ch)) {
      after_dash = false;
    } else if (ch == '-' && !after_dash) {
      after_dash = true;
    } else {
      return false;
    }
  }

  return !after_dash;
}

void plain_text(const InlineNode& node, TextMode mode, std::string& out) {
  switch (node.kind) {
    case InlineNode::Kind::Break:
      if (mode != TextMode::Label) {
        out += ' ';
      }
      return;
    case InlineNode::Kind::Html:
      if (mode == TextMode::NameCell && is_placeholder_html(node.value)) {
        out += node.value;
      }
      return;
    case InlineNode::Kind::Image:
      out += node.value;
      return;
    case InlineNode::Kind::Code:
    case InlineNode::Kind::Text:
      out += node.value;
      return;
    default:
      for (const auto& child : node.children) {
        plain_text(child, mode, out);
      }
  }
}

std::string nodes_text(const std::vector<InlineNode>& nodes, TextMode mode) {
  std::string out;

  for (const auto& node : nodes) {
    plain_text(node, mode, out);
  }

  return out;
}

bool has_any_of(std::string_view value, std::string_view characters) {
  return value.find_first_of(characters) != std::string_view::npos;
}

std::string lower_ascii(std::string_view value) {
  std::string out{value};
  std::ranges::transform(out, out.begin(), ascii_lower);
  return out;
}

} // namespace

bool is_ascii_punctuation(char32_t code_point) {
  return (code_point >= 0x21 && code_point <= 0x2f) || (code_point >= 0x3a && code_point <= 0x40)
    || (code_point >= 0x5b && code_point <= 0x60) || (code_point >= 0x7b && code_point <= 0x7e);
}

bool is_unicode_punctuation(char32_t code_point) {
  if (code_point < 0x80) {
    return is_ascii_punctuation(code_point);
  }

  const auto* end = std::end(kPunctuationRanges);
  const auto* found = std::upper_bound(std::begin(kPunctuationRanges), end, code_point, [](char32_t value, const CodePointRange& range) {
    return value < range.first;
  });

  if (found == std::begin(kPunctuationRanges)) {
    return false;
  }

  --found;
  return code_point >= found->first && code_point <= found->last;
}

bool is_unicode_whitespace(char32_t code_point) {
  switch (code_point) {
    case 0x09:
    case 0x0a:
    case 0x0b:
    case 0x0c:
    case 0x0d:
    case 0x20:
    case 0xa0:
    case 0x1680:
    case 0x2028:
    case 0x2029:
    case 0x202f:
    case 0x205f:
    case 0x3000:
    case 0xfeff:
      return true;
    default:
      return code_point >= 0x2000 && code_point <= 0x200a;
  }
}

char32_t decode_utf8_at(std::string_view text, std::size_t offset, std::size_t& length) {
  const auto byte = [&](std::size_t index) { return static_cast<unsigned char>(text[index]); };
  const auto lead = byte(offset);
  length = 1;

  if (lead < 0x80) {
    return lead;
  }

  std::size_t count = 0;
  char32_t code_point = 0;

  if ((lead & 0xe0U) == 0xc0U) {
    count = 1;
    code_point = lead & 0x1fU;
  } else if ((lead & 0xf0U) == 0xe0U) {
    count = 2;
    code_point = lead & 0x0fU;
  } else if ((lead & 0xf8U) == 0xf0U) {
    count = 3;
    code_point = lead & 0x07U;
  } else {
    return 0xfffd;
  }

  for (std::size_t index = 1; index <= count; ++index) {
    if (offset + index >= text.size() || (byte(offset + index) & 0xc0U) != 0x80U) {
      return 0xfffd;
    }

    code_point = (code_point << 6U) | (byte(offset + index) & 0x3fU);
  }

  length = count + 1;
  return code_point;
}

char32_t decode_utf8_before(std::string_view text, std::size_t offset) {
  if (offset == 0) {
    return 0;
  }

  auto start = offset - 1;

  while (start > 0 && offset - start < 4 && (static_cast<unsigned char>(text[start]) & 0xc0U) == 0x80U) {
    --start;
  }

  std::size_t length = 0;
  const auto code_point = decode_utf8_at(text, start, length);
  return start + length == offset ? code_point : 0xfffd;
}

void append_utf8(std::string& out, char32_t code_point) {
  if (code_point < 0x80) {
    out += static_cast<char>(code_point);
  } else if (code_point < 0x800) {
    out += static_cast<char>(0xc0U | (code_point >> 6U));
    out += static_cast<char>(0x80U | (code_point & 0x3fU));
  } else if (code_point < 0x10000) {
    out += static_cast<char>(0xe0U | (code_point >> 12U));
    out += static_cast<char>(0x80U | ((code_point >> 6U) & 0x3fU));
    out += static_cast<char>(0x80U | (code_point & 0x3fU));
  } else {
    out += static_cast<char>(0xf0U | (code_point >> 18U));
    out += static_cast<char>(0x80U | ((code_point >> 12U) & 0x3fU));
    out += static_cast<char>(0x80U | ((code_point >> 6U) & 0x3fU));
    out += static_cast<char>(0x80U | (code_point & 0x3fU));
  }
}

bool decode_character_reference(std::string_view body, std::string& out) {
  if (body.empty()) {
    return false;
  }

  if (body.front() == '#') {
    const bool hex = body.size() > 1 && (body[1] == 'x' || body[1] == 'X');
    const auto digits = body.substr(hex ? 2 : 1);

    if (digits.empty() || digits.size() > (hex ? 6U : 7U)) {
      return false;
    }

    char32_t value = 0;

    for (const char ch : digits) {
      if (hex ? !is_hex_digit(ch) : !is_ascii_digit(ch)) {
        return false;
      }

      const auto digit = is_ascii_digit(ch) ? ch - '0' : ascii_lower(ch) - 'a' + 10;
      value = value * (hex ? 16 : 10) + static_cast<char32_t>(digit);
    }

    // micromark-util-decode-numeric-character-reference.
    if (value < 9 || value == 11 || (value > 13 && value < 32) || (value > 126 && value < 160)
        || (value > 55295 && value < 57344) || (value > 64975 && value < 65008)
        || (value & 65535U) == 65535U || (value & 65535U) == 65534U || value > 1114111) {
      append_utf8(out, 0xfffd);
    } else {
      append_utf8(out, value);
    }

    return true;
  }

  if (body.size() > 31 || !std::ranges::all_of(body, is_ascii_alnum)) {
    return false;
  }

  const auto* end = std::end(kNamedEntities);
  const auto* found = std::lower_bound(std::begin(kNamedEntities), end, body, [](const NamedEntity& entity, std::string_view name) {
    return std::string_view{entity.name} < name;
  });

  if (found == end || std::string_view{found->name} != body) {
    return false;
  }

  out += found->value;
  return true;
}

std::string normalize_reference_label(std::string_view label) {
  // micromark normalizeIdentifier: collapse whitespace, trim, case-fold
  // (ASCII here; other scripts compare as written).
  return lower_ascii(collapse_whitespace(label));
}

ReferenceDefinitions collect_reference_definitions(std::string_view markdown) {
  ReferenceDefinitions definitions;
  std::size_t start = 0;

  while (start <= markdown.size()) {
    auto end = markdown.find('\n', start);

    if (end == std::string_view::npos) {
      end = markdown.size();
    }

    auto line = markdown.substr(start, end - start);
    std::size_t indent = 0;

    while (indent < line.size() && indent < 3 && line[indent] == ' ') {
      ++indent;
    }

    line.remove_prefix(indent);

    if (line.starts_with("[")) {
      const auto close = line.find("]:");

      if (close != std::string_view::npos && close > 1) {
        auto label = line.substr(1, close - 1);
        const bool footnote = label.starts_with("^");

        if (footnote) {
          label.remove_prefix(1);
        }

        const auto rest = js_trim(line.substr(close + 2));
        const auto normalized = normalize_reference_label(label);

        if (!normalized.empty() && label.find('[') == std::string_view::npos && label.find(']') == std::string_view::npos) {
          if (footnote) {
            definitions.footnotes.insert(normalized);
          } else if (!rest.empty() || end < markdown.size()) {
            definitions.links.insert(normalized);
          }
        }
      }
    }

    if (end == markdown.size()) {
      break;
    }

    start = end + 1;
  }

  return definitions;
}

std::vector<InlineNode> parse_inline(std::string_view source, const InlineOptions& options) {
  return InlineParser{source, options}.run();
}

void merge_text_nodes(std::vector<InlineNode>& nodes) {
  std::vector<InlineNode> merged;
  merged.reserve(nodes.size());

  for (auto& node : nodes) {
    if (!node.children.empty()) {
      merge_text_nodes(node.children);
    }

    if (node.kind == InlineNode::Kind::Text && node.value.empty() && node.begin == node.end) {
      continue;
    }

    if (node.kind == InlineNode::Kind::Text && !merged.empty() && merged.back().kind == InlineNode::Kind::Text) {
      merged.back().value += node.value;
      merged.back().end = node.end;
      continue;
    }

    merged.push_back(std::move(node));
  }

  nodes = std::move(merged);
}

std::string collapse_whitespace(std::string_view value) {
  std::string out;
  bool pending_space = false;
  std::size_t offset = 0;

  while (offset < value.size()) {
    std::size_t length = 0;
    const auto code_point = decode_utf8_at(value, offset, length);

    if (is_unicode_whitespace(code_point) && !(length == 1 && code_point >= 0x80)) {
      pending_space = true;
    } else {
      if (pending_space && !out.empty()) {
        out += ' ';
      }

      pending_space = false;
      out.append(value.substr(offset, length));
    }

    offset += length;
  }

  return out;
}

std::string js_trim(std::string_view value) {
  std::size_t start = 0;
  std::size_t end = value.size();

  while (start < end) {
    std::size_t length = 0;
    const auto code_point = decode_utf8_at(value, start, length);

    if (!is_unicode_whitespace(code_point) || (length == 1 && code_point >= 0x80)) {
      break;
    }

    start += length;
  }

  while (end > start) {
    auto previous = end - 1;

    while (previous > start && (static_cast<unsigned char>(value[previous]) & 0xc0U) == 0x80U) {
      --previous;
    }

    std::size_t length = 0;
    const auto code_point = decode_utf8_at(value, previous, length);

    if (previous + length != end || !is_unicode_whitespace(code_point) || (length == 1 && code_point >= 0x80)) {
      break;
    }

    end = previous;
  }

  return std::string{value.substr(start, end - start)};
}

std::string phrasing_to_comparable(const std::vector<InlineNode>& nodes) {
  return collapse_whitespace(nodes_text(nodes, TextMode::Comparable));
}

std::string name_cell_to_comparable(const std::vector<InlineNode>& nodes) {
  return collapse_whitespace(nodes_text(nodes, TextMode::NameCell));
}

std::string directive_label_to_text(std::string_view raw) {
  // LABEL_MARKDOWN_PATTERN: /[\\`*_~&<[\]!]/
  if (!has_any_of(raw, "\\`*_~&<[]!")) {
    return std::string{raw};
  }

  // The renderer parses " " + label as a document; the no-break space keeps
  // it inline and counts as whitespace for flanking, as the start does here.
  return nodes_text(parse_inline(raw), TextMode::Label);
}

std::string reference_label_to_text(std::string_view raw) {
  std::string out;
  std::size_t code = 0;

  for (std::size_t index = 0; index < raw.size(); ++index) {
    const char ch = raw[index];

    if (ch == '\\' && code == 0) {
      out += ch;

      if (index + 1 < raw.size()) {
        out += raw[index + 1];
      }

      ++index;
      continue;
    }

    if (ch == '`') {
      std::size_t run = 1;

      while (index + run < raw.size() && raw[index + run] == '`') {
        ++run;
      }

      if (code == 0) {
        code = run;
      } else if (code == run) {
        code = 0;
      }

      out.append(raw.substr(index, run));
      index += run - 1;
      continue;
    }

    if (ch == '<' && code == 0) {
      out += "\\<";
    } else {
      out += ch;
    }
  }

  return collapse_whitespace(directive_label_to_text(out));
}

std::string attribute_to_comparable(std::string_view value) {
  // INLINE_MARKDOWN_PATTERN: /[\\`*_~&<[\]!@]|:\/\/|www\./i
  const auto lower = lower_ascii(value);

  if (!has_any_of(value, "\\`*_~&<[]!@") && lower.find("://") == std::string::npos && lower.find("www.") == std::string::npos) {
    return collapse_whitespace(value);
  }

  return phrasing_to_comparable(parse_inline(value));
}

std::string decode_directive_attribute_value(std::string_view value, char quote) {
  if (!has_any_of(value, "\\&")) {
    return std::string{value};
  }

  const char delimiter = quote == 0 ? '"' : quote;

  if (quote == 0 && value.find('"') != std::string_view::npos) {
    return std::string{value};
  }

  // A blank line (/\r?\n[\t ]*\r?\n/) ends a link title.
  for (std::size_t index = 0; index < value.size(); ++index) {
    if (value[index] != '\n') {
      continue;
    }

    auto probe = index + 1;

    while (probe < value.size() && (value[probe] == ' ' || value[probe] == '\t')) {
      ++probe;
    }

    if (probe < value.size() && value[probe] == '\r') {
      ++probe;
    }

    if (probe < value.size() && value[probe] == '\n') {
      return std::string{value};
    }
  }

  // The value read as a CommonMark link title: escapes and references decode,
  // an unescaped delimiter means it is not a title (kept as written).
  std::string out;

  for (std::size_t index = 0; index < value.size(); ++index) {
    const char ch = value[index];

    if (ch == '\\' && index + 1 < value.size() && is_ascii_punctuation(static_cast<unsigned char>(value[index + 1]))) {
      out += value[index + 1];
      ++index;
      continue;
    }

    if (ch == delimiter) {
      return std::string{value};
    }

    if (ch == '&') {
      const auto semicolon = value.find(';', index + 1);

      if (semicolon != std::string_view::npos && semicolon - index <= 33) {
        std::string decoded;

        if (decode_character_reference(value.substr(index + 1, semicolon - index - 1), decoded)) {
          out += decoded;
          index = semicolon;
          continue;
        }
      }
    }

    out += ch;
  }

  // A trailing backslash escapes the closing delimiter: not a title.
  if (!value.empty() && value.back() == '\\') {
    std::size_t run = 0;

    while (run < value.size() && value[value.size() - 1 - run] == '\\') {
      ++run;
    }

    if (run % 2 == 1) {
      return std::string{value};
    }
  }

  return out;
}

} // namespace pmdocs::markdown
