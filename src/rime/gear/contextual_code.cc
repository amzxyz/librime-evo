// Copyright RIME Developers
// Distributed under the BSD License
//
#include <rime/gear/contextual_code.h>

#include <algorithm>
#include <cctype>
#include <boost/regex.hpp>
#include <rime/commit_history.h>
#include <rime/config.h>
#include <rime/context.h>
#include <rime/engine.h>
#include <rime/key_event.h>
#include <rime/key_table.h>
#include <rime/schema.h>

namespace rime {
namespace {

constexpr size_t kWindow = RIME_EDITOR_CONTEXT_MAX_BYTES;

char LowerAscii(char ch) {
  return ch >= 'A' && ch <= 'Z' ? ch + ('a' - 'A') : ch;
}

string FoldAscii(string text) {
  std::transform(text.begin(), text.end(), text.begin(), LowerAscii);
  return text;
}

// All keys derived from one rule share its literal sets or compiled pattern.
struct Before {
  using LiteralSet = boost::unordered_set<string, StringHash, std::equal_to<>>;
  map<size_t, LiteralSet> literals;
  boost::regex pattern;

  size_t Load(const an<ConfigItem>& item) {
    if (auto list = As<ConfigList>(item)) {
      for (const auto& entry : *list) {
        auto value = As<ConfigValue>(entry);
        if (value && !value->str().empty())
          literals[value->str().size()].insert(FoldAscii(value->str()));
      }
      return literals.empty() ? 0 : literals.rbegin()->first;
    }
    if (auto value = As<ConfigValue>(item); value && !value->str().empty()) {
      try {
        pattern.assign("(?:" + value->str() + ")\\z");
        return kWindow;
      } catch (const boost::regex_error& e) {
        LOG(WARNING) << "invalid contextual_code pattern: " << e.what();
      }
    }
    return 0;
  }

  // The match must include all pending keys and some committed text. A token
  // wholly inside the composition belongs to the recognizer.
  size_t Match(std::string_view text,
               std::string_view folded,
               size_t pending) const {
    if (literals.empty()) {
      boost::match_results<std::string_view::const_iterator> match;
      try {
        if (boost::regex_search(text.begin(), text.end(), match, pattern) &&
            static_cast<size_t>(match.length()) > pending)
          return match.length();
      } catch (const std::runtime_error& e) {
        LOG(WARNING) << "contextual_code match failed: " << e.what();
      }
      return 0;
    }
    for (const auto& [length, values] : literals) {
      if (length > folded.size())
        break;
      if (length > pending &&
          values.contains(folded.substr(folded.size() - length)))
        return length;
    }
    return 0;
  }
};

}  // namespace

struct ContextualCode::Binding {
  an<const Before> before;
  // Empty for the trigger. Otherwise output + typed suffix prefix.
  string tail;
  string output;
};

void ContextualCode::AddRule(const ConfigMap& rule) {
  auto accept = rule.GetValue("accept");
  auto output = rule.GetValue("output");
  if (!accept || accept->str().size() != 1 || accept->str()[0] < 0x20 ||
      accept->str()[0] > 0x7e || !output || output->str().empty()) {
    LOG(WARNING) << "invalid contextual_code key or output";
    return;
  }
  auto before = New<Before>();
  const size_t length = before->Load(rule.Get("before"));
  if (!length) {
    LOG(WARNING) << "missing contextual_code before";
    return;
  }
  const char key = accept->str()[0];
  triggers_.set(key);
  bindings_[key].push_back({before, {}, output->str()});
  max_length_ = (std::max)(max_length_, length);

  auto suffixes = As<ConfigList>(rule.Get("direct_suffixes"));
  if (!suffixes)
    return;
  // Compile distinct continuation steps, not the Cartesian product of
  // host names and suffixes. "com" and "cn" share the same first step.
  set<string> seen;
  for (const auto& entry : *suffixes) {
    auto suffix = As<ConfigValue>(entry);
    if (!suffix || suffix->str().empty() ||
        output->str().size() + suffix->str().size() > kWindow ||
        !std::all_of(suffix->str().begin(), suffix->str().end(),
                     [](unsigned char c) { return c >= 0x21 && c <= 0x7e; })) {
      LOG(WARNING) << "invalid contextual_code direct suffix";
      continue;
    }
    string prefix = FoldAscii(output->str());
    for (char ch : suffix->str()) {
      const char lower = LowerAscii(ch);
      if (seen.insert(prefix + lower).second) {
        bindings_[lower].push_back({before, prefix, {}});
        if (lower >= 'a' && lower <= 'z')
          bindings_[lower - 'a' + 'A'].push_back({before, prefix, {}});
        max_length_ = (std::max)(max_length_, length + prefix.size());
      }
      prefix += lower;
    }
  }
}

ContextualCode::ContextualCode(const Ticket& ticket) : Processor(ticket) {
  if (name_space_ == "processor")
    name_space_ = "contextual_code";
  auto config = ticket.schema ? ticket.schema->config() : nullptr;
  auto rules = config ? config->GetList(name_space_ + "/rules") : nullptr;
  if (!rules)
    return;
  for (const auto& item : *rules) {
    if (auto rule = As<ConfigMap>(item))
      AddRule(*rule);
  }
  if (bindings_.empty())
    return;
  Context* ctx = engine_->context();
  generation_ = ctx->editor_context_generation();
  history_bytes_ = kWindow;
  commit_ = engine_->sink().connect(
      [this, ctx](const string& text) { TrackCommit(*ctx, text.size()); });
  unhandled_ = ctx->unhandled_key_notifier().connect(
      [this](Context* ctx, const KeyEvent& key) {
        const int ch = key.keycode();
        if (key.release() || (ch >= XK_Shift_L && ch <= XK_Hyper_R))
          return;
        const bool thru = !key.modifier() && ch >= 0x20 && ch <= 0x7e;
        TrackCommit(*ctx, thru ? 1 : 0);
      });
}

ContextualCode::~ContextualCode() = default;

void ContextualCode::TrackCommit(const Context& ctx, size_t bytes) {
  matched_tail_.clear();
  if (!bytes || generation_ != ctx.editor_context_generation()) {
    generation_ = ctx.editor_context_generation();
    history_bytes_ = 0;
  }
  history_bytes_ = (std::min)(kWindow, history_bytes_ + bytes);
}

string ContextualCode::TextBeforeCaret(const Context& ctx) const {
  if (const auto& editor = ctx.editor_context()) {
    if (editor->has_selection.value_or(false))
      return {};
    if (editor->text_before) {
      const auto& text = *editor->text_before;
      return text.substr(text.size() - (std::min)(text.size(), max_length_));
    }
  }
  if (generation_ != ctx.editor_context_generation() || !history_bytes_)
    return {};
  if (!matched_tail_.empty())
    return matched_tail_;
  const auto& history = ctx.commit_history();
  string before;
  for (auto it = history.rbegin(); it != history.rend(); ++it) {
    const size_t remaining =
        (std::min)(history_bytes_, max_length_) - before.size();
    const size_t n = (std::min)(remaining, it->text.size());
    before.insert(0, it->text, it->text.size() - n, n);
    if (n == remaining)
      break;
  }
  return before;
}

string ContextualCode::Match(const Context& ctx,
                             char key,
                             string* next_tail) const {
  const auto& input = ctx.input();
  if (key < 0x20 || key > 0x7e || (!input.empty() && !triggers_.test(key)))
    return {};
  const auto bindings = bindings_.find(key);
  if (bindings == bindings_.end() || input.size() >= max_length_ ||
      input.size() > kWindow || ctx.caret_pos() != input.size() ||
      ctx.get_option("ascii_mode") ||
      (std::ispunct(static_cast<unsigned char>(key)) &&
       ctx.get_option("ascii_punct")))
    return {};
  for (const auto& segment : ctx.composition()) {
    if (segment.selected_index || segment.HasUserSelection() ||
        (segment.status >= Segment::kSelected && !segment.HasTag("raw")))
      return {};
  }
  string text = TextBeforeCaret(ctx);
  if (text.empty())
    return {};
  text += input;
  const auto folded = FoldAscii(text);
  for (const auto& binding : bindings->second) {
    const auto& tail = binding.tail;
    if (!tail.empty() &&
        (!input.empty() || folded.size() <= tail.size() ||
         folded.compare(folded.size() - tail.size(), tail.size(), tail) != 0))
      continue;
    const size_t end = text.size() - tail.size();
    const size_t length = binding.before->Match(
        std::string_view(text).substr(0, end),
        std::string_view(folded).substr(0, end), input.size());
    if (!length)
      continue;
    string result = tail.empty() ? binding.output : string(1, key);
    // A symbol panel may have supplied part of the match outside Rime. Bridge
    // only this suffix until the editor reports the actual caret again.
    if (next_tail && ctx.editor_context() &&
        length + tail.size() + result.size() <= kWindow)
      *next_tail = text.substr(end - length) + result;
    return result;
  }
  return {};
}

string ContextualCode::PreviewPunctuation(char key) const {
  return Match(*engine_->context(), key);
}

ProcessResult ContextualCode::ProcessKeyEvent(const KeyEvent& event) {
  if (event.release() || event.ctrl() || event.alt() || event.super() ||
      event.keycode() < 0x20 || event.keycode() > 0x7e)
    return kNoop;
  auto* ctx = engine_->context();
  string next_tail;
  auto output = Match(*ctx, static_cast<char>(event.keycode()), &next_tail);
  if (output.empty())
    return kNoop;
  engine_->CommitText(ctx->input() + output);
  matched_tail_ = std::move(next_tail);
  if (const auto& editor = ctx->editor_context())
    ctx->SetEditorContext(Context::EditorContext{editor->id, {}, {}, {}});
  // Clear the raw-key buffer maintained by ascii_composer even if no
  // composition was started for this key.
  ctx->Clear();
  return kAccepted;
}

}  // namespace rime
